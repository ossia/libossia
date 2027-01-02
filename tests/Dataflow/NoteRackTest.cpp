#include "NoteRackRig.hpp"

#include <random>

using Catch::Approx;
using events = std::vector<event>;
using points = std::vector<std::pair<int64_t, float>>;

static libremidi::ump on_channel(libremidi::ump m, int channel)
{
  m.data[0] |= uint32_t(channel) << 16;
  return m;
}
static libremidi::ump pressure(int pitch, int value, int64_t at)
{
  libremidi::ump m;
  m.data[0] = uint32_t(cmidi2_ump_midi1_paf(0, 0, pitch, value));
  m.timestamp = at;
  return m;
}
static events only(const events& all, std::string_view what)
{
  events res;
  for(auto& e : all)
    if(e.second.starts_with(what))
      res.push_back(e);
  return res;
}

TEST_CASE("The attack of a pad is whole from its first sample", "[note_rack]")
{
  rack_rig r;
  auto p = r.add_pad(36);
  r.to_play = {note(true, 36, 700), note(false, 36, 900), note(true, 37, 950)};
  r.run_to(2048);
  CHECK(r.heard[699] == 0.);
  CHECK(r.heard[700] == 0.5);
  // The sampler decides what a note off does: the pad goes on ringing
  CHECK(r.heard[2047] == 0.5);
  CHECK(p->received == events{{700, "on 60"}, {900, "off 60"}});
}

TEST_CASE("A cut pad fades, then its graph is told to stop", "[note_rack]")
{
  const int frames = GENERATE(16, 100, 512, 2048);
  rack_rig r{frames};
  auto open = r.add_pad(46);
  auto closed = r.add_pad(42);
  closed->level = 0.;
  closed->cuts = {0};
  closed->settings.sends = 62;
  r.update();
  r.to_play = {note(true, 46, 700), note(true, 42, 1000), note(false, 46, 3000)};
  r.run_to(4096);

  CHECK(r.heard[999] == 0.5);
  for(int k : {0, 1, 100, 200, 238})
    CHECK(r.heard[1000 + k] == Approx(0.5 * (1. - (k + 1.) / fade)));
  CHECK(r.heard[1000 + fade] == Approx(0.).margin(1e-9));
  CHECK(
      open->received
      == events{{700, "on 60"}, {1000 + fade, "cc 120"}, {1000 + fade, "off 60"}});
  CHECK(r.notes_heard == events{{700, "on 60"}, {1000, "off 60"}, {1000, "on 62"}});
}

TEST_CASE("A note off during the fade goes through at once", "[note_rack]")
{
  rack_rig r;
  auto open = r.add_pad(46);
  auto closed = r.add_pad(42);
  closed->cuts = {0};
  r.update();
  r.to_play = {note(true, 46, 700), note(true, 42, 1000), note(false, 46, 1100)};
  r.run_to(2048);
  CHECK(
      open->received
      == events{{700, "on 60"}, {1100, "off 60"}, {1000 + fade, "cc 120"}});
}

TEST_CASE("Two pads that cut each other both play on the same sample", "[note_rack]")
{
  const bool swapped = GENERATE(false, true);
  rack_rig r;
  auto a = r.add_pad(42);
  auto b = r.add_pad(46);
  auto c = r.add_pad(50);
  a->cuts = {1, 2};
  b->cuts = {0};
  a->level = 0.25;
  b->level = 0.125;
  r.update();
  r.to_play = {note(true, 50, 100), note(true, 42, 1000), note(true, 46, 1000)};
  if(swapped)
    std::swap(r.to_play[1], r.to_play[2]);
  r.run_to(2048);
  CHECK(r.heard[999] == 0.5);
  CHECK(r.heard[2047] == 0.375);
  CHECK(a->received == events{{1000, "on 60"}});
  CHECK(b->received == events{{1000, "on 60"}});
  CHECK(only(c->received, "cc 120") == events{{1000 + fade, "cc 120"}});
}

TEST_CASE("A pad that sounds is not cut by one that starts with it", "[note_rack]")
{
  const bool swapped = GENERATE(false, true);
  rack_rig r;
  auto a = r.add_pad(42);
  auto b = r.add_pad(46);
  a->cuts = {1};
  r.update();
  r.to_play = {note(true, 46, 100), note(true, 42, 1000), note(true, 46, 1000)};
  if(swapped)
    std::swap(r.to_play[1], r.to_play[2]);
  r.run_to(2048);
  CHECK(b->received == events{{100, "on 60"}, {1000, "on 60"}});
  CHECK(r.heard[1000] == Approx(1.));
  CHECK(r.heard[2047] == Approx(1.));
}

TEST_CASE("A hit during the fade ends the sound before, then starts", "[note_rack]")
{
  rack_rig r;
  auto open = r.add_pad(46);
  auto closed = r.add_pad(42);
  closed->level = 0.;
  closed->cuts = {0};
  r.update();
  r.to_play = {note(true, 46, 700), note(true, 42, 1000), note(true, 46, 1120)};
  r.run_to(2048);
  CHECK(
      open->received
      == events{{700, "on 60"}, {1120, "cc 120"}, {1120, "off 60"}, {1120, "on 60"}});
  // What was left of the sound before goes on fading under the new one
  const double left = r.heard[1119];
  CHECK(left == Approx(0.25));
  CHECK(r.heard[1120] == Approx(0.5 + left));
  CHECK(r.heard[1120 + fade / 2] == Approx(0.5 + left / 2));
  CHECK(r.heard[1120 + fade] == Approx(0.5));
}

TEST_CASE("The same pad again: the graph decides, or the pad cuts itself", "[note_rack]")
{
  const bool cuts = GENERATE(false, true);
  rack_rig r;
  auto p = r.add_pad(36);
  p->settings.cuts_itself = cuts;
  r.update();
  r.to_play = {note(true, 36, 100), note(false, 36, 200), note(true, 36, 1000)};
  r.run_to(2048);
  CHECK(only(p->received, "cc 120").size() == (cuts ? 1 : 0));
  CHECK(r.heard[1000] == Approx(cuts ? 1. : 0.5));
  CHECK(r.heard[2047] == Approx(0.5));
}

TEST_CASE("A note off goes to the pads that got its note on", "[note_rack]")
{
  rack_rig r;
  auto a = r.add_pad(36);
  auto b = r.add_pad(38);
  r.to_play = {note(true, 36, 100), note(false, 36, 1500), note(false, 38, 1600)};
  r.run_to(1024);
  REQUIRE(a->received == events{{100, "on 60"}});

  SECTION("the pads exchange their notes")
  {
    std::swap(a->note, b->note);
    r.update();
    r.run_to(2048);
    CHECK(a->received == events{{100, "on 60"}, {1500, "off 60"}});
    CHECK(b->received.empty());
    CHECK_FALSE(a->state->shown.on());
  }
  SECTION("the pads change places")
  {
    std::swap(r.pads[0], r.pads[1]);
    r.update();
    r.run_to(2048);
    CHECK(a->received == events{{100, "on 60"}, {1500, "off 60"}});
    CHECK(b->received.empty());
  }
  SECTION("the pad sends another note")
  {
    a->settings.sends = 72;
    r.update();
    r.run_to(2048);
    CHECK(a->received == events{{100, "on 60"}, {1500, "off 60"}});
  }
  SECTION("the pad is muted: it ends with the fade")
  {
    a->enabled = false;
    r.update();
    r.run_to(2048);
    CHECK(
        a->received
        == events{{100, "on 60"}, {1024 + fade, "cc 120"}, {1024 + fade, "off 60"}});
    CHECK(r.heard[1024] < 0.5);
    CHECK(r.heard[1024 + fade] == Approx(0.).margin(1e-9));
  }
  SECTION("the graph is replaced: the new one never got the note")
  {
    r.replace_graph(*a);
    a->received.clear();
    r.run_to(2048);
    CHECK(a->received.empty());
    CHECK(r.heard[1023] == 0.5);
    CHECK(r.heard[1024 + fade / 2] == Approx(0.25).margin(0.01));
    CHECK(r.heard[1024 + fade] == Approx(0.).margin(1e-9));
    // What it had started further on is stopped
    CHECK(r.notes_heard == events{{100, "on 60"}, {1024, "off 60"}});
  }
}

TEST_CASE("Notes that start and end on one sample end", "[note_rack]")
{
  const bool swapped = GENERATE(false, true);
  rack_rig r;
  auto p = r.add_pad(36);
  r.to_play = {note(true, 36, 100), note(false, 36, 100)};
  if(swapped)
    std::swap(r.to_play[0], r.to_play[1]);
  // Again, while the key is held: the note off is that of the first
  r.to_play.push_back(note(true, 36, 600));
  r.to_play.push_back(note(true, 36, 800));
  r.to_play.push_back(note(false, 36, 800));
  r.to_play.push_back(note(false, 36, 900));
  r.run_to(1024);
  CHECK(
      p->received
      == events{
          {100, "on 60"},
          {100, "off 60"},
          {600, "on 60"},
          {800, "off 60"},
          {800, "on 60"},
          {900, "off 60"}});
  CHECK(r.values_heard == points{{100, 1.f}, {600, 2.f}, {800, 3.f}});
}

TEST_CASE("The pressure follows the note, the rest goes to all", "[note_rack]")
{
  rack_rig r;
  auto a = r.add_pad(36);
  auto b = r.add_pad(38);
  b->enabled = false;
  r.update();
  r.to_play
      = {note(true, 36, 100), cc(64, 127, 150), pressure(36, 50, 200),
         pressure(38, 50, 210), note(false, 36, 300), pressure(36, 50, 310),
         cc(64, 0, 400)};
  // The pressure keeps its note: 0xA
  r.run_to(512);
  CHECK(
      a->received
      == events{
          {100, "on 60"}, {150, "cc 64"}, {200, "cc 60"}, {300, "off 60"}, {400, "cc 64"}});
  // The pedal goes up even on a muted pad
  CHECK(b->received == events{{150, "cc 64"}, {400, "cc 64"}});
}

TEST_CASE("A panic goes through every pad", "[note_rack]")
{
  const int silence = GENERATE(120, 123);
  rack_rig r;
  r.passes_silences = true;
  auto played = r.add_pad(36);
  auto closed = r.add_pad(38);
  auto muted = r.add_pad(40);
  muted->enabled = false;
  r.update();
  r.to_play = {note(true, 36, 100), cc(silence, 0, 200)};
  r.run_to(512);
  const std::pair<int64_t, std::string> all{200, "cc " + std::to_string(silence)};
  CHECK(played->received == events{{100, "on 60"}, all});
  CHECK(closed->received == events{all});
  CHECK(muted->received == events{all});
  // What each of them gives, as a pad that sounds does
  std::erase_if(r.notes_heard, [&](const auto& e) { return e != all; });
  CHECK(r.notes_heard == events{all, all, all});
}

TEST_CASE("What stops a pad that is cut stays in it", "[note_rack]")
{
  rack_rig r;
  r.passes_silences = true;
  auto open = r.add_pad(46);
  auto closed = r.add_pad(42);
  closed->cuts = {0};
  r.update();
  r.to_play = {note(true, 46, 700), note(true, 42, 1000)};
  r.run_to(2048);
  CHECK(only(open->received, "cc 120").size() == 1);
  CHECK(only(r.notes_heard, "cc 120").empty());
}

TEST_CASE("A pad plays all the notes of its range, as far apart as the keys", "[note_rack][range]")
{
  rack_rig r;
  auto a = r.add_pad(36);
  a->last = 48;
  a->settings.sends = 60;
  r.update();

  SECTION("each key has its own note, and its own end")
  {
    r.to_play
        = {note(true, 35, 10),  note(true, 36, 100), note(true, 40, 110),
           note(true, 48, 120), note(true, 49, 130), note(false, 40, 200),
           note(false, 36, 300), note(false, 48, 310)};
    r.run_to(512);
    CHECK(
        a->received
        == events{
            {100, "on 60"},
            {110, "on 64"},
            {120, "on 72"},
            {200, "off 64"},
            {300, "off 60"},
            {310, "off 72"}});
    CHECK(a->state->strikes.empty());
    // Those of its range were played
    CHECK(r.rack->unanswered[1].load() == ((1u << (35 - 32)) | (1u << (49 - 32))));
  }
  SECTION("the pressure of a key goes to its note")
  {
    r.to_play
        = {note(true, 36, 100), note(true, 43, 110), pressure(43, 50, 200),
           pressure(36, 50, 210)};
    r.run_to(512);
    CHECK(only(a->received, "cc") == events{{200, "cc 67"}, {210, "cc 60"}});
  }
  SECTION("what it sends stays a note")
  {
    a->settings.sends = 120;
    r.update();
    r.to_play
        = {note(true, 44, 100), note(true, 48, 110), note(false, 44, 200),
           note(false, 48, 300)};
    r.run_to(512);
    CHECK(only(a->received, "on") == events{{100, "on 127"}, {110, "on 127"}});
    // A voice held twice is stopped once more to start again
    CHECK(only(a->received, "off") == events{{110, "off 127"}, {300, "off 127"}});
  }
  SECTION("any key cuts, and any key closes a pad that is toggled")
  {
    auto b = r.add_pad(60);
    a->cuts = {1};
    a->settings.toggled = true;
    r.update();
    r.to_play
        = {note(true, 60, 100), note(true, 45, 600), note(false, 45, 700),
           note(true, 38, 1300)};
    r.run_to(2048);
    CHECK(only(b->received, "cc 120") == events{{600 + fade, "cc 120"}});
    CHECK(only(a->received, "on") == events{{600, "on 69"}});
    CHECK(only(a->received, "off") == events{{1300, "off 69"}});
    CHECK(a->state->strikes.empty());
  }
  SECTION("all notes off ends all of them")
  {
    r.to_play = {note(true, 36, 100), note(true, 43, 110), cc(123, 0, 200)};
    r.run_to(512);
    const auto at = [&](std::string_view what) { return !only(a->received, what).empty(); };
    CHECK((at("cc 123") || (at("off 60") && at("off 67"))));
  }
}

TEST_CASE("The keys that are held end whatever the range is by then", "[note_rack][range]")
{
  rack_rig r;
  auto a = r.add_pad(36);
  a->last = 48;
  r.update();
  r.to_play
      = {note(true, 36, 100), note(true, 42, 110), note(true, 48, 120),
         note(false, 42, 600), note(false, 48, 610), note(false, 36, 620)};
  r.run_to(512);
  REQUIRE(only(a->received, "on").size() == 3);

  SECTION("shorter")
  {
    a->last = 40;
  }
  SECTION("one note")
  {
    a->last = 0;
  }
  SECTION("elsewhere, and transposed")
  {
    a->note = 80;
    a->last = 90;
    a->settings.sends = 12;
  }
  r.update();
  r.run_to(1024);
  CHECK(
      only(a->received, "off")
      == events{{600, "off 66"}, {610, "off 72"}, {620, "off 60"}});
  CHECK(a->state->strikes.empty());
}

TEST_CASE("Two pads share the notes that both have", "[note_rack][range]")
{
  rack_rig r;
  auto low = r.add_pad(36);
  auto high = r.add_pad(48);
  low->last = 52;
  high->last = 60;
  high->settings.sends = 0;
  r.update();
  r.to_play
      = {note(true, 40, 100), note(true, 50, 110), note(true, 58, 120),
         note(false, 50, 200)};
  r.run_to(512);
  CHECK(
      low->received
      == events{{100, "on 64"}, {110, "on 74"}, {200, "off 74"}});
  CHECK(high->received == events{{110, "on 2"}, {120, "on 10"}, {200, "off 2"}});
}

TEST_CASE("A muted pad cuts nothing, a pad without a graph does", "[note_rack]")
{
  rack_rig r;
  auto a = r.add_pad(36);
  auto muted = r.add_pad(38);
  auto empty = r.add_pad(40, false);
  muted->cuts = {0};
  muted->enabled = false;
  empty->cuts = {0};
  r.update();
  r.to_play = {note(true, 36, 100), note(true, 38, 600), note(true, 40, 1200)};
  r.run_to(2048);
  CHECK(r.heard[1199] == 0.5);
  CHECK(r.heard[1200 + fade] == Approx(0.).margin(1e-9));
}

TEST_CASE("Each note that is held is ended, however many there are", "[note_rack]")
{
  rack_rig r;
  auto p = r.add_pad(36);
  const int n = 100;
  for(int i = 0; i < n; i++)
  {
    auto m = on_channel(note(true, 36, i), i % 16);
    m.data[0] |= uint32_t(i / 16) << 24;
    r.to_play.push_back(m);
    m.data[0] = (m.data[0] & ~0x00100000u);
    m.timestamp = 1000 + i;
    r.to_play.push_back(m);
  }
  r.run_to(2048);
  CHECK(only(p->received, "on").size() == n);
  CHECK(only(p->received, "off").size() == n);
  CHECK(p->state->strikes.empty());
}

TEST_CASE("Pedals go up however many messages there are", "[note_rack]")
{
  const uint32_t pedal = GENERATE(64, 66, 69);
  const bool midi1 = GENERATE(false, true);
  const auto cc = [&](int channel, uint32_t num, uint32_t v, int64_t at) {
    libremidi::ump m;
    m.data[0] = (midi1 ? 0x20B00000u : 0x40B00000u) | uint32_t(channel) << 16 | num << 8
                | (midi1 ? v : 0u);
    m.data[1] = midi1 ? 0u : v * 0x02000000u;
    m.timestamp = at;
    return m;
  };
  rack_rig r;
  auto p = r.add_pad(36);
  const auto capacity = p->state->out->messages.capacity();
  r.to_play = {cc(0, pedal, 127, 5), cc(3, pedal, 127, 5), note(true, 36, 10),
               note(false, 36, 600)};
  r.run_to(1024);
  for(std::size_t i = 0; i < 2 * capacity; i++)
    r.to_play.push_back(cc(0, 1, i % 128, 1030));
  r.to_play.push_back(cc(0, pedal, 0, 1100));
  r.to_play.push_back(cc(3, pedal, 0, 1101));
  p->received.clear();
  r.run_to(1536);
  const auto up = "cc " + std::to_string(pedal);
  CHECK(only(p->received, up) == events{{1100, up}, {1101, up}});
  CHECK(p->state->refused > 0);
  CHECK(p->state->out->messages.capacity() == capacity);

  // One that has no room to go up does not go down.
  p->received.clear();
  r.to_play.clear();
  for(std::size_t i = 0; i < 2 * capacity; i++)
    r.to_play.push_back(cc(i % 16, pedal, 127, 1540));
  for(int c = 0; c < 16; c++)
    r.to_play.push_back(cc(c, pedal, 0, 1600));
  r.run_to(2048);
  midi_note_tracker t;
  for(auto& m : p->state->out->messages)
    t.track(m);
  CHECK(t.empty());
  CHECK(p->state->out->messages.capacity() == capacity);
}

TEST_CASE("A pad cut among many messages is silent", "[note_rack]")
{
  rack_rig r;
  auto a = r.add_pad(36);
  auto b = r.add_pad(38);
  b->cuts = {0};
  r.update();
  r.to_play = {note(true, 36, 10), note(true, 38, 600)};
  for(int i = 0; i < 400; i++)
    r.to_play.push_back(cc(1, i % 128, 601));
  r.run_to(2048);
  CHECK(only(a->received, "cc 120").size() == 1);
  CHECK(only(a->received, "off").size() == 1);
  CHECK(!a->sounding);
}

TEST_CASE("A pad is not hit by what comes before the rack plays", "[note_rack]")
{
  rack_rig r;
  auto p = r.add_pad(36);
  const int hits = GENERATE(0, 1);

  SECTION("It starts inside of a buffer")
  {
    r.parts = {{300, 512}};
    r.to_play = {cc(1, 5, 10), note(true, 36, 20), note(false, 36, 30)};
    if(hits)
    {
      r.to_play.push_back(note(true, 36, 310));
      r.to_play.push_back(note(false, 36, 320));
    }
    r.run_to(512);
    r.parts.clear();
    r.run_to(1024);
    auto expected = events{{300, "cc 1"}};
    if(hits)
      expected.insert(expected.end(), {{310, "on 60"}, {320, "off 60"}});
    CHECK(p->received == expected);
    CHECK(r.notes_heard.size() == std::size_t(hits));
    CHECK(p->state->hits == uint32_t(hits));
    CHECK(!p->state->held);
  }
  SECTION("Between two parts, notes end and none starts")
  {
    r.parts = {{0, 100}, {100, 100}, {300, 512}};
    r.to_play = {note(true, 36, 50), note(false, 36, 200), note(true, 36, 210)};
    r.run_to(512);
    CHECK(p->received == events{{50, "on 60"}, {99, "off 60"}});
  }
  SECTION("Asked from its view")
  {
    r.rack->ask(p->state->id, 90);
    r.parts = {{0, 0}};
    r.run_to(512);
    CHECK(p->received.empty());
    r.parts = {{300, 512}};
    r.run_to(1024);
    CHECK(p->received == events{{812, "on 60"}});
    r.rack->ask(p->state->id, 0);
    r.run_to(1536);
    CHECK(p->received == events{{812, "on 60"}, {1324, "off 60"}});
  }
}

TEST_CASE("A pad asked for and played holds until both let go", "[note_rack]")
{
  rack_rig r;
  auto p = r.add_pad(36);
  r.listen(*p, {rack_event::gate});
  const bool asked_first = GENERATE(false, true);
  const bool asked_ends_first = GENERATE(false, true);
  const auto ask = [&](uint8_t v) { r.rack->ask(p->state->id, v); };
  const auto play = [&](bool on) { r.to_play = {note(on, 36, r.date)}; };

  asked_first ? ask(90) : play(true);
  r.run_to(512);
  asked_first ? play(true) : ask(90);
  r.run_to(1024);
  CHECK(p->state->held);
  asked_ends_first ? ask(0) : play(false);
  r.run_to(1536);
  CHECK(p->state->held);
  CHECK(p->state->shown.on());
  // One voice, started again
  const events both{{0, "on 60"}, {512, "off 60"}, {512, "on 60"}};
  CHECK(p->received == both);

  asked_ends_first ? play(false) : ask(0);
  r.run_to(2048);
  CHECK(!p->state->held);
  CHECK(!p->state->shown.on());
  auto all = both;
  all.push_back({1536, "off 60"});
  CHECK(p->received == all);
  r.run_to(4096);
  CHECK(p->received == all);
}

TEST_CASE("The notes that a pad makes in two UMP groups end in both", "[note_rack]")
{
  rack_rig r;
  auto p = r.add_pad(36);
  p->notes->f = [](midi_inlet& in, midi_outlet& out, const token_request&) {
    for(auto m : in->messages)
      out->messages.push_back(m);
  };
  const auto in_group = [](int group, bool on, int64_t at) {
    auto m = note(on, 36, at);
    m.data[0] = (m.data[0] & 0xF0FFFFFFu) | uint32_t(group) << 24;
    return m;
  };
  r.to_play = {in_group(0, true, 10), in_group(1, true, 20), in_group(0, false, 600),
               in_group(1, false, 700)};
  r.run_to(1024);
  CHECK(
      r.notes_heard
      == events{{10, "on 60"}, {20, "on 60"}, {600, "off 60"}, {700, "off 60"}});
}

TEST_CASE("What was asked of a pad ends whatever its note is by then", "[note_rack]")
{
  rack_rig r;
  auto p = r.add_pad(36);
  r.listen(*p, {rack_event::gate});
  r.rack->ask(p->state->id, 90);
  r.run_to(512);
  REQUIRE(p->state->held);

  SECTION("Another note")
  {
    p->note = 37;
    p->settings.sends = GENERATE(60, 72);
    r.update();
    r.rack->ask(p->state->id, 0);
    r.run_to(1024);
    CHECK(p->received == events{{0, "on 60"}, {512, "off 60"}});
    CHECK(!p->state->held);
    CHECK(!p->state->shown.on());
    CHECK(p->numbers(rack_event::gate) == points{{0, 1.f}, {512, 0.f}});
  }
  SECTION("Asked again after the change")
  {
    p->note = 37;
    r.update();
    r.rack->ask(p->state->id, 90);
    r.run_to(1024);
    r.rack->ask(p->state->id, 0);
    r.run_to(1536);
    CHECK(only(p->received, "off") == events{{512, "off 60"}, {1024, "off 60"}});
    CHECK(!p->state->held);
  }
  SECTION("A key holds the same voice")
  {
    r.to_play = {note(true, 36, 600), note(false, 36, 1600)};
    r.run_to(1024);
    p->note = 37;
    r.update();
    r.rack->ask(p->state->id, 0);
    r.run_to(1536);
    CHECK(p->state->held);
    CHECK(only(p->received, "off") == events{{600, "off 60"}});
    r.run_to(2048);
    CHECK(!p->state->held);
    CHECK(only(p->received, "off") == events{{600, "off 60"}, {1600, "off 60"}});
  }
  SECTION("The key of the note ends nothing of it")
  {
    r.to_play = {note(false, 36, 600)};
    r.run_to(1024);
    CHECK(p->state->held);
    CHECK(only(p->received, "off").empty());
  }
}

TEST_CASE("Every pad that is asked to end does", "[note_rack]")
{
  constexpr int count = 65;
  rack_rig r;
  for(int i = 0; i < count; i++)
    r.add_pad(uint8_t(i));
  const auto ask = [&](int from, int to, uint8_t velocity) {
    for(int i = from; i < to; i++)
      r.rack->ask(r.pads[i]->state->id, velocity);
  };
  const auto held = [&] {
    return ossia::count_if(r.pads, [](const auto& p) { return p->state->held.load(); });
  };
  ask(0, 32, 90);
  r.run_to(512);
  ask(32, 64, 90);
  r.run_to(1024);
  ask(64, 65, 90);
  r.run_to(1536);
  REQUIRE(held() == count);

  const bool again = GENERATE(false, true);
  ask(0, count, 0);
  if(again)
    ask(64, 65, 90);
  r.run_to(2048);
  CHECK(held() == 0);
  for(auto& p : r.pads)
    CHECK(only(p->received, "off") == events{{1536, "off 60"}});

  ask(64, 65, 90);
  r.run_to(3072);
  CHECK(held() == 1);
  CHECK(only(r.pads[64]->received, "off").size() == 1);
}

TEST_CASE("A voice held twice is stopped once", "[note_rack]")
{
  rack_rig r;
  auto a = r.add_pad(36);
  auto b = r.add_pad(38);
  b->cuts = {0};
  r.update();
  r.rack->ask(a->state->id, 90);
  r.to_play = {note(true, 36, 10), note(true, 38, 600)};
  r.run_to(2048);
  CHECK(
      only(a->received, "off")
      == events{{10, "off 60"}, {600 + fade, "off 60"}});
}

TEST_CASE("Values pass while the pad is held, or every other hit", "[note_rack]")
{
  rack_rig r;
  auto p = r.add_pad(36);
  p->values->f = [](auto&, value_outlet& out, const token_request& tk) {
    out->write_value(float(tk.prev_date.impl), 0);
    out->write_value(float(tk.prev_date.impl + 256), 256);
  };

  SECTION("held")
  {
    p->settings.back_to = -1.f;
    r.update();
    r.to_play = {note(true, 36, 600), note(false, 36, 1100)};
    r.run_to(2048);
    CHECK(
        r.values_heard
        == points{{600, 512.f}, {768, 768.f}, {1024, 1024.f}, {1100, -1.f}});
  }
  SECTION("a hit that ends at once is still seen")
  {
    r.to_play = {note(true, 36, 600), note(false, 36, 600)};
    r.run_to(1024);
    CHECK(r.values_heard == points{{600, 512.f}});
  }
  SECTION("a hit that ends at once, on the last sample of the buffer")
  {
    p->settings.back_to = -1.f;
    r.update();
    p->values->f = [](auto&, value_outlet& out, const token_request& tk) {
      out->write_value(float(tk.prev_date.impl), 511);
    };
    int64_t last = 0;
    r.values->f = [&, before = r.values->f](auto& in, auto& out, const token_request& tk) {
      for(auto& v : in->get_data())
        last = std::max<int64_t>(last, v.timestamp);
      before(in, out, tk);
    };
    r.to_play = {note(true, 36, 1023), note(false, 36, 1023)};
    r.run_to(2048);
    CHECK(r.values_heard == points{{1023, 512.f}, {1023, -1.f}});
    CHECK(last == 511);
  }
  SECTION("toggled")
  {
    p->settings.toggled = true;
    r.update();
    r.to_play
        = {note(true, 36, 600), note(false, 36, 610), note(true, 36, 1100),
           note(false, 36, 1110)};
    r.run_to(2048);
    CHECK(r.values_heard == points{{600, 512.f}, {768, 768.f}, {1024, 1024.f}});
  }
  SECTION("cut at once, whoever still holds the note")
  {
    auto q = r.add_pad(38);
    q->cuts = {0};
    q->values->f = [](auto&, auto&, auto&) { };
    r.update();
    r.to_play = {note(true, 36, 600), note(true, 38, 700)};
    r.run_to(2048);
    CHECK(r.values_heard == points{{600, 512.f}});
  }
}

TEST_CASE("A toggled pad holds its notes until it is hit again", "[note_rack][toggle]")
{
  rack_rig r;
  auto p = r.add_pad(36);
  p->settings.toggled = true;
  r.listen(*p, {rack_event::on, rack_event::off, rack_event::gate});
  const auto cc = [](int controller, int channel, int64_t at) {
    libremidi::ump m;
    m.data[0] = uint32_t(cmidi2_ump_midi1_cc(0, channel, controller, 0));
    m.timestamp = at;
    return m;
  };
  const events once{{100, "on 60"}};
  r.to_play = {note(true, 36, 100), note(false, 36, 200)};
  r.run_to(1024);
  REQUIRE(p->received == once);
  CHECK(p->state->held);
  CHECK(p->state->open);
  CHECK(p->state->hits == 1);

  SECTION("The next hit ends them, the one after starts again")
  {
    r.to_play
        = {note(true, 36, 1100), note(false, 36, 1200), note(true, 36, 2100),
           note(false, 36, 2200)};
    r.run_to(1536);
    CHECK(p->received == events{{100, "on 60"}, {1100, "off 60"}});
    CHECK(!p->state->held);
    CHECK(!p->state->open);
    CHECK(p->state->hits == 1);
    r.run_to(3072);
    CHECK(
        p->received == events{{100, "on 60"}, {1100, "off 60"}, {2100, "on 60"}});
    CHECK(p->numbers(rack_event::gate) == points{{100, 1.f}, {1100, 0.f}, {2100, 1.f}});
    CHECK(p->said[int(rack_event::on)].size() == 2);
    CHECK(p->said[int(rack_event::off)].size() == 1);
  }
  SECTION("Both at the same sample")
  {
    r.to_play = {note(true, 36, 1100), note(false, 36, 1100)};
    r.run_to(1536);
    CHECK(p->received == events{{100, "on 60"}, {1100, "off 60"}});
    r.to_play = {note(true, 36, 1600), note(false, 36, 1600)};
    r.run_to(2048);
    CHECK(p->state->held);
    CHECK(p->received.back() == event{1600, "on 60"});
  }
  SECTION("The one that ends them cuts nothing")
  {
    auto q = r.add_pad(38);
    p->cuts = {1};
    r.update();
    r.to_play = {note(true, 38, 1100), note(true, 36, 1200)};
    r.run_to(3072);
    CHECK(p->received.back() == event{1200, "off 60"});
    CHECK(q->received == events{{1100, "on 60"}});
    CHECK(q->state->held);
  }
  SECTION("A cut ends them too, and the next hit starts them")
  {
    auto q = r.add_pad(38);
    q->cuts = {0};
    r.update();
    const int64_t again = GENERATE(1150, 2000);
    r.to_play = {note(true, 38, 1100), note(true, 36, again)};
    r.run_to(3072);
    CHECK(only(p->received, "off").size() == 1);
    CHECK(p->received.back() == event{again, "on 60"});
    CHECK(p->state->held);
    CHECK(p->numbers(rack_event::gate).back() == std::pair<int64_t, float>{again, 1.f});
  }
  SECTION("Cut and hit at once")
  {
    auto q = r.add_pad(38);
    q->cuts = {0};
    r.update();
    r.to_play = {note(true, 36, 1100), note(true, 38, 1100)};
    r.run_to(3072);
    CHECK(only(p->received, "off").size() == 1);
    CHECK(!p->state->held);
    CHECK(!p->state->open);
  }
  SECTION("So do All Notes Off and All Sound Off")
  {
    const int controller = GENERATE(120, 123);
    r.to_play = {cc(controller, 1, 1100)};
    r.run_to(1536);
    CHECK(p->state->held);
    r.to_play = {cc(controller, 0, 1600)};
    r.run_to(2048);
    CHECK(!p->state->held);
    CHECK(!p->state->open);
    CHECK(only(p->received, "off") == events{{1600, "off 60"}});
    r.to_play = {note(true, 36, 2100)};
    r.run_to(2560);
    CHECK(p->received.back() == event{2100, "on 60"});
  }
  SECTION("A mute")
  {
    p->enabled = false;
    r.update();
    r.run_to(2048);
    CHECK(only(p->received, "off").size() == 1);
    CHECK(!p->state->held);
    p->enabled = true;
    r.update();
    r.to_play = {note(true, 36, 2100)};
    r.run_to(2560);
    CHECK(p->received.back() == event{2100, "on 60"});
    CHECK(p->state->held);
  }
  SECTION("Another note, another key: it is the same pad")
  {
    p->note = 50;
    p->settings.sends = 72;
    r.update();
    r.to_play = {note(true, 36, 1100), note(true, 50, 1200)};
    r.run_to(1536);
    CHECK(p->received == events{{100, "on 60"}, {1200, "off 60"}});
  }
  SECTION("No longer toggled: nothing holds it")
  {
    p->settings.toggled = false;
    r.update();
    r.run_to(1536);
    CHECK(p->received == events{{100, "on 60"}, {1024, "off 60"}});
    CHECK(!p->state->held);
    CHECK(!p->state->open);
  }
  SECTION("The stop")
  {
    r.rack->start();
    CHECK(!p->state->held);
    CHECK(!p->state->open);
    r.to_play = {note(true, 36, 1100)};
    r.run_to(1536);
    CHECK(p->received.back() == event{1100, "on 60"});
    CHECK(p->state->held);
  }
  SECTION("The rack plays from elsewhere")
  {
    r.rack->request_restart();
    r.run_to(1536);
    CHECK(only(p->received, "off") == events{{1024, "off 60"}});
    CHECK(!p->state->held);
    r.to_play = {note(true, 36, 1600)};
    r.run_to(2048);
    CHECK(p->received.back() == event{1600, "on 60"});
    CHECK(p->state->held);
  }
}

TEST_CASE("Toggled while a key is down, the pad stays on", "[note_rack][toggle]")
{
  rack_rig r;
  auto p = r.add_pad(36);
  r.to_play = {note(true, 36, 100), note(false, 36, 1100), note(true, 36, 1600)};
  r.run_to(512);
  p->settings.toggled = true;
  r.update();
  r.run_to(1536);
  CHECK(p->state->held);
  p->settings.toggled = false;
  SECTION("until the next hit") { }
  SECTION("and held again by its key")
  {
    r.to_play = {note(true, 36, 1600), note(false, 36, 1700)};
    r.run_to(2048);
    r.to_play = {note(true, 36, 2100)};
    r.run_to(2560);
    r.update();
    r.run_to(3072);
    CHECK(p->state->held);
    return;
  }
  r.run_to(2048);
  CHECK(p->received == events{{100, "on 60"}, {1600, "off 60"}});
}

TEST_CASE("Every note that a toggled pad holds ends", "[note_rack][toggle]")
{
  rack_rig r;
  auto p = r.add_pad(36);
  p->settings.toggled = true;
  r.update();
  r.to_play
      = {note(true, 36, 100), on_channel(note(true, 36, 100), 3), note(false, 36, 200),
         on_channel(note(false, 36, 210), 3), on_channel(note(true, 36, 600), 5)};
  r.run_to(1024);
  CHECK(only(p->received, "on") == events{{100, "on 60"}, {100, "on 60"}});
  CHECK(only(p->received, "off") == events{{600, "off 60"}, {600, "off 60"}});
}

TEST_CASE("The mouse toggles a pad as a key does", "[note_rack][toggle]")
{
  rack_rig r;
  auto p = r.add_pad(36);
  p->settings.toggled = true;
  r.update();
  const auto click = [&] {
    r.rack->ask(p->state->id, 90);
    r.rack->ask(p->state->id, 0);
  };
  click();
  r.run_to(1024);
  CHECK(p->received == events{{0, "on 60"}});
  SECTION("again")
  {
    click();
    r.run_to(2048);
    CHECK(p->received == events{{0, "on 60"}, {1024, "off 60"}});
  }
  SECTION("then a key")
  {
    r.to_play = {note(true, 36, 1100), note(false, 36, 1200)};
    r.run_to(2048);
    CHECK(p->received == events{{0, "on 60"}, {1100, "off 60"}});
  }
  SECTION("twice at once")
  {
    click();
    click();
    r.run_to(2048);
    CHECK(p->received.back() == event{1024, "on 60"});
    CHECK(p->state->held);
    CHECK(p->state->open);
  }
}

TEST_CASE("Held, what takes no notes fades with the key", "[note_rack][toggle]")
{
  const int frames = GENERATE(64, 512);
  rack_rig r{frames};
  auto p = r.add_pad(36);
  auto sampler = r.add_pad(38);
  p->settings.takes_notes = false;
  p->sound->f = [&](auto&, audio_outlet& out, const token_request&) {
    out->set_channels(1);
    out->channel(0).assign(r.frames, 0.5);
  };
  p->notes->f = [](auto&, auto&, auto&) { };
  p->values->f = [](auto&, auto&, auto&) { };
  r.update();
  r.to_play
      = {note(true, 36, 1100), note(false, 36, 2100), note(true, 36, 2150),
         note(false, 36, 3100)};
  r.run_to(4096);
  CHECK(r.heard[1099] == 0.);
  CHECK(r.heard[1100] == 0.5);
  CHECK(r.heard[2099] == 0.5);
  CHECK(r.heard[2100 + 48] < 0.45);
  CHECK(r.heard[2150 + fade] == Approx(0.5));
  CHECK(r.heard[3100 + fade / 2] == Approx(0.25).margin(0.01));
  CHECK(r.heard[3100 + fade] == Approx(0.).margin(1e-9));
  CHECK(r.heard[4095] == 0.);

  // Two keys: with the last one
  p->state->hits = 0;
  r.rack->ask(p->state->id, 90);
  r.to_play = {note(true, 36, 4200), note(false, 36, 4300)};
  r.run_to(5120);
  CHECK(r.heard[5119] == 0.5);
  r.rack->ask(p->state->id, 0);
  r.run_to(6144);
  CHECK(r.heard[6143] == 0.);

  // What takes the notes decides by itself
  r.to_play = {note(true, 38, 6200), note(false, 38, 6300)};
  r.run_to(8192);
  CHECK(r.heard[8191] == 0.5);
  CHECK(sampler->state->heard.on());
}

TEST_CASE("Without notes to end, a toggled pad fades", "[note_rack][toggle]")
{
  rack_rig r;
  auto p = r.add_pad(36);
  p->settings.toggled = true;
  p->settings.takes_notes = false;
  r.update();
  p->sound->f = [&](auto&, audio_outlet& out, const token_request&) {
    out->set_channels(1);
    out->channel(0).assign(r.frames, 0.5);
  };
  r.to_play
      = {note(true, 36, 100), note(false, 36, 200), note(true, 36, 1100),
         note(false, 36, 1200), note(true, 36, 2100)};
  r.run_to(2560);
  CHECK(r.heard[99] == 0.);
  CHECK(r.heard[1099] == 0.5);
  CHECK(r.heard[1100 + fade / 2] == Approx(0.25).margin(0.01));
  CHECK(r.heard[1100 + fade] == Approx(0.).margin(1e-9));
  CHECK(r.heard[2099] == 0.);
  CHECK(r.heard[2100] == 0.5);
}

TEST_CASE("The rack starts again from nothing", "[note_rack]")
{
  rack_rig r;
  auto p = r.add_pad(36);
  r.to_play = {note(true, 36, 100), note(false, 36, 1500)};
  r.run_to(1024);
  r.rack->start();
  for(auto& m : p->mixes)
    m->start();
  p->sounding = false;
  r.run_to(2048);
  CHECK(p->received == events{{100, "on 60"}});
  CHECK(r.heard[1024] == 0.);
}

TEST_CASE("Volume and pan reach the sound without a step", "[note_rack]")
{
  rack_rig r;
  auto p = r.add_pad(36);
  r.to_play = {note(true, 36, 0)};
  r.run_to(512);
  p->settings.volume = 0.5f;
  r.update();
  r.run_to(1536);
  CHECK(r.heard[511] == 0.5);
  double step = 0.;
  for(int i = 512; i < 1024; i++)
    step = std::max(step, std::abs(r.heard[i] - r.heard[i - 1]));
  CHECK(step < 0.001);
  CHECK(r.heard[1100] == Approx(0.25));
}

TEST_CASE("A mix starts with what its pad has when it first plays", "[note_rack]")
{
  auto pad = std::make_shared<rack_pad>(0);
  auto mix = make_rack_mix(audio_port::which, pad);
  // As the rack does between the two
  pad->now.volume = 0.f;
  pad->now.pan = 1.f;
  pad->generation++;
  pad->heard.begin();
  pad->heard.set(0, true);

  execution_state e;
  e.bufferSize = 64;
  e.sampleRate = 48000;
  auto& in = mix->root_inputs()[0]->cast<audio_port>();
  in.set_channels(2);
  for(auto& c : in)
    c.assign(64, 1.);
  token_request tk;
  tk.date = ossia::time_value{64};
  tk.start_sample = 0;
  tk.length_sample = 64;
  mix->run(tk, {&e});
  const auto& out = mix->root_outputs()[0]->cast<audio_port>();
  REQUIRE(out.channels() == 2);
  for(auto& c : out)
    for(double v : c)
      REQUIRE(v == 0.);
}

TEST_CASE("A note asked for one pad goes to no other", "[note_rack]")
{
  rack_rig r;
  auto a = r.add_pad(36);
  auto b = r.add_pad(36);
  auto c = r.add_pad(42);
  c->cuts = {1};
  a->level = 0.25;
  r.update();
  r.to_play = {note(true, 36, 100)};
  r.run_to(512);
  CHECK(a->received.size() == 1);
  CHECK(b->received.size() == 1);
  CHECK(a->state->hits == 1);
  CHECK(a->state->held);
  CHECK(!c->state->held);

  r.rack->ask(a->state->id, 90);
  r.run_to(1024);
  CHECK(a->received == events{{100, "on 60"}, {512, "off 60"}, {512, "on 60"}});
  CHECK(b->received.size() == 1);
  CHECK(a->state->hits == 2);
  CHECK(b->state->hits == 1);

  // As a hit from a note: it cuts what the pad cuts
  r.rack->ask(c->state->id, 90);
  r.run_to(2048);
  CHECK(only(b->received, "cc 120") == events{{1024 + fade, "cc 120"}});
  CHECK(only(a->received, "cc 120").empty());
  CHECK(c->state->held);
  CHECK(!b->state->held);

  r.rack->ask(c->state->id, 0);
  r.run_to(2560);
  CHECK(c->received == events{{1024, "on 60"}, {2048, "off 60"}});
  CHECK(!c->state->held);
  CHECK(a->state->held);

  // Of a pad that is not there, or before the rack starts: nothing
  r.rack->ask(1234, 90);
  r.rack->ask(b->state->id, 90);
  r.rack->start();
  CHECK(!a->state->held);
  const auto n = b->received.size();
  r.run_to(3072);
  CHECK(b->received.size() == n);
}

using dates = std::vector<int64_t>;
static const auto basic
    = {rack_event::on, rack_event::off, rack_event::gate, rack_event::velocity};
static const auto expressive
    = {rack_event::pressure, rack_event::bend, rack_event::slide};

static libremidi::ump raw(uint32_t w0, uint32_t w1, int64_t at)
{
  libremidi::ump m;
  m.data[0] = w0;
  m.data[1] = w1;
  m.timestamp = at;
  return m;
}
//! status: with the channel, as in MIDI 1.
static libremidi::ump m1(int status, int a, int b, int64_t at)
{
  return raw(0x20000000u | status << 16 | a << 8 | b, 0, at);
}
static libremidi::ump m2(int status, int a, int b, uint32_t v, int64_t at)
{
  return raw(0x40000000u | status << 16 | a << 8 | b, v, at);
}
static void check_points_near(const points& a, const points& b)
{
  REQUIRE(a.size() == b.size());
  for(std::size_t i = 0; i < a.size(); i++)
  {
    CHECK(a[i].first == b[i].first);
    CHECK(a[i].second == Approx(b[i].second).margin(1e-3));
  }
}

TEST_CASE("A pad says its hits at their sample", "[note_rack][events]")
{
  rack_rig r;
  auto p = r.add_pad(36);
  auto other = r.add_pad(38);
  r.listen(*p, basic);
  r.listen(*other, basic);

  SECTION("several in one buffer, the last one while it is open")
  {
    r.to_play
        = {m1(0x90, 36, 127, 10), m1(0x80, 36, 0, 40), m1(0x90, 36, 64, 100),
           m1(0x90, 36, 32, 200), m1(0x80, 36, 0, 600)};
    r.run_to(1024);
    CHECK(p->dates(rack_event::on) == dates{10, 100, 200});
    CHECK(p->dates(rack_event::off) == dates{40, 200, 600});
    CHECK(
        p->numbers(rack_event::gate)
        == points{{10, 1.f}, {40, 0.f}, {100, 1.f}, {200, 0.f}, {200, 1.f}, {600, 0.f}});
    check_points_near(
        p->numbers(rack_event::velocity),
        {{10, 1.f}, {100, 64 / 127.f}, {200, 32 / 127.f}});
    CHECK(p->said[int(rack_event::on)][0].second.target<ossia::impulse>());
    CHECK(p->said[int(rack_event::gate)][0].second.target<bool>());
    CHECK(p->said[int(rack_event::velocity)][0].second.target<float>());
    for(auto& s : other->said)
      CHECK(s.empty());
  }
  SECTION("at the last sample, for nothing")
  {
    r.to_play = {note(true, 36, 511), note(false, 36, 511)};
    r.run_to(1024);
    CHECK(p->numbers(rack_event::gate) == points{{511, 1.f}, {511, 0.f}});
    CHECK(p->dates(rack_event::off) == dates{511});
  }
  SECTION("toggled")
  {
    p->settings.toggled = true;
    r.update();
    r.to_play
        = {note(true, 36, 10), note(false, 36, 20), note(true, 36, 600),
           note(false, 36, 610)};
    r.run_to(1024);
    CHECK(p->numbers(rack_event::gate) == points{{10, 1.f}, {600, 0.f}});
    CHECK(p->dates(rack_event::off) == dates{600});
    CHECK(p->dates(rack_event::on) == dates{10});
  }
  SECTION("the velocity of MIDI 2")
  {
    r.to_play = {m2(0x90, 36, 0, 0x80000000u, 10)};
    r.run_to(512);
    check_points_near(p->numbers(rack_event::velocity), {{10, 0.5f}});
  }
}

TEST_CASE("Whatever closes a pad ends its gate", "[note_rack][events]")
{
  rack_rig r;
  auto p = r.add_pad(36);
  auto cutter = r.add_pad(38);
  cutter->cuts = {0};
  r.listen(*p, basic);
  r.to_play = {note(true, 36, 100)};
  r.run_to(512);
  REQUIRE(p->numbers(rack_event::gate) == points{{100, 1.f}});

  SECTION("a cut")
  {
    r.to_play = {note(true, 38, 700)};
    r.run_to(1536);
    CHECK(p->numbers(rack_event::gate) == points{{100, 1.f}, {700, 0.f}});
    CHECK(p->dates(rack_event::off) == dates{700});
  }
  SECTION("a mute")
  {
    p->enabled = false;
    r.update();
    r.run_to(1536);
    CHECK(p->numbers(rack_event::gate) == points{{100, 1.f}, {512, 0.f}});
    CHECK(p->dates(rack_event::off) == dates{512});
  }
  SECTION("a new start")
  {
    r.rack->start();
    r.run_to(1536);
    CHECK(p->numbers(rack_event::gate) == points{{100, 1.f}, {512, 0.f}});
    CHECK(p->dates(rack_event::off) == dates{512});
  }
  SECTION("not another graph, that never had the note")
  {
    r.replace_graph(*p);
    r.run_to(1536);
    CHECK(p->numbers(rack_event::gate) == points{{100, 1.f}});
  }
}

TEST_CASE("A pad has the pressure of its notes", "[note_rack][events]")
{
  rack_rig r;
  auto a = r.add_pad(36);
  auto b = r.add_pad(38);
  r.listen(*a, expressive);
  r.listen(*b, expressive);

  SECTION("that of a note")
  {
    r.to_play
        = {m1(0x90, 36, 100, 10), m1(0x90, 38, 100, 20), m1(0xA0, 36, 127, 30),
           m2(0xA0, 38, 0, 0x40000000u, 40), m1(0x80, 36, 0, 50),
           m1(0xA0, 36, 64, 60), m1(0x90, 36, 100, 700)};
    r.run_to(1024);
    check_points_near(
        a->numbers(rack_event::pressure), {{10, 0.f}, {30, 1.f}, {700, 0.f}});
    check_points_near(b->numbers(rack_event::pressure), {{20, 0.f}, {40, 0.25f}});
  }
  SECTION("that of the channel, for all that it holds")
  {
    r.to_play
        = {m1(0x90, 36, 100, 10), m1(0xD0, 127, 0, 20), m1(0x90, 38, 100, 30),
           m2(0xD0, 0, 0, 0x80000000u, 40), m1(0x80, 36, 0, 50), m1(0xD0, 0, 0, 60)};
    r.run_to(512);
    check_points_near(
        a->numbers(rack_event::pressure), {{10, 0.f}, {20, 1.f}, {40, 0.5f}});
    check_points_near(
        b->numbers(rack_event::pressure), {{30, 0.f}, {40, 0.5f}, {60, 0.f}});
  }
  SECTION("one that comes with the hit counts, before the note or after")
  {
    const bool before = GENERATE(false, true);
    r.to_play = {m1(0x90, 36, 100, 10), m1(0xD0, 127, 0, 10)};
    if(before)
      std::swap(r.to_play[0], r.to_play[1]);
    r.run_to(512);
    REQUIRE(!a->said[int(rack_event::pressure)].empty());
    CHECK(a->numbers(rack_event::pressure).back() == std::pair<int64_t, float>{10, 1.f});
  }
  SECTION("the last note that holds the pad")
  {
    r.to_play
        = {m1(0x90, 36, 100, 10), m1(0x91, 36, 100, 20), m1(0xD0, 127, 0, 30),
           m1(0xD1, 64, 0, 40),   m1(0x81, 36, 0, 50),   m1(0xD0, 127, 0, 60)};
    r.run_to(512);
    check_points_near(
        a->numbers(rack_event::pressure),
        {{10, 0.f}, {20, 0.f}, {40, 64 / 127.f}, {50, 1.f}, {60, 1.f}});
  }
}

TEST_CASE("Each pad has the expression of its own MPE notes", "[note_rack][events]")
{
  const bool declared = GENERATE(false, true);
  rack_rig r;
  auto a = r.add_pad(36);
  auto b = r.add_pad(38);
  r.listen(*a, expressive);
  r.listen(*b, expressive);
  if(declared)
    r.to_play = {m1(0xB0, 101, 0, 0), m1(0xB0, 100, 6, 0), m1(0xB0, 6, 15, 0)};
  r.run_to(512);
  a->received.clear();
  b->received.clear();

  // What a controller sends before a note is for it.
  r.to_play
      = {m1(0xE1, 0, 0x60, 600), m1(0xB1, 74, 127, 600), m1(0x91, 36, 100, 601),
         m1(0x92, 38, 100, 610), m1(0xE2, 0, 0, 620),    m1(0xD1, 127, 0, 630),
         m1(0xB2, 74, 0, 640),   m1(0xE0, 0, 0x50, 700), m1(0x81, 36, 0, 710),
         m1(0xE1, 0, 0x40, 720), m1(0xD1, 0, 0, 730)};
  r.run_to(1024);
  check_points_near(a->numbers(rack_event::bend), {{601, 0.5f}, {700, 0.75f}});
  check_points_near(a->numbers(rack_event::slide), {{601, 1.f}});
  check_points_near(a->numbers(rack_event::pressure), {{601, 0.f}, {630, 1.f}});
  check_points_near(
      b->numbers(rack_event::bend), {{610, 0.f}, {620, -1.f}, {700, -0.75f}});
  check_points_near(b->numbers(rack_event::slide), {{610, 0.5f}, {640, 0.f}});
  check_points_near(b->numbers(rack_event::pressure), {{610, 0.f}});
  CHECK(
      a->received
      == events{
          {601, "cc 0"},
          {601, "cc 74"},
          {601, "on 60"},
          {630, "cc 127"},
          {700, "cc 0"},
          {710, "off 60"}});
  CHECK(
      b->received
      == events{{610, "on 60"}, {620, "cc 0"}, {640, "cc 74"}, {700, "cc 0"}});
}

TEST_CASE("The zones of MPE have their own masters", "[note_rack][events]")
{
  rack_rig r;
  auto low = r.add_pad(36);
  auto high = r.add_pad(38);
  r.listen(*low, expressive);
  r.listen(*high, expressive);
  r.to_play
      = {m1(0xB0, 101, 0, 0),  m1(0xB0, 100, 6, 0), m1(0xB0, 6, 5, 0),
         m2(0x2F, 0, 6, uint32_t(5) << 25, 0),
         m1(0x91, 36, 100, 10), m1(0x9E, 38, 100, 10)};
  r.run_to(512);
  r.to_play = {m1(0xD0, 127, 0, 600), m1(0xDF, 64, 0, 610)};
  r.run_to(1024);
  check_points_near(low->numbers(rack_event::pressure), {{10, 0.f}, {600, 1.f}});
  check_points_near(high->numbers(rack_event::pressure), {{10, 0.f}, {610, 64 / 127.f}});
}

TEST_CASE("A note comes after what its channels had", "[note_rack][events]")
{
  rack_rig r;
  auto a = r.add_pad(36);
  r.to_play
      = {m1(0xE1, 0, 0, 2), m1(0xE0, 0x7F, 0x7F, 4), m1(0xE2, 0, 0, 6),
         m1(0x91, 36, 100, 10), m1(0x91, 36, 100, 20)};
  r.run_to(512);
  CHECK(
      a->received
      == events{{10, "cc 127"}, {10, "cc 0"}, {10, "on 60"}, {20, "on 60"}});
}

TEST_CASE("The channel of MIDI 1 speaks to the pads it holds", "[note_rack][events]")
{
  rack_rig r;
  auto a = r.add_pad(36);
  auto b = r.add_pad(38);
  r.listen(*a, {rack_event::bend});
  r.listen(*b, {rack_event::bend});
  // The first channel plays: it is not the master of the others.
  r.to_play
      = {m1(0x90, 36, 100, 10), m1(0x91, 38, 100, 20), m1(0xE0, 0x7F, 0x7F, 30),
         m1(0xE1, 0, 0, 40)};
  r.run_to(512);
  check_points_near(a->numbers(rack_event::bend), {{10, 0.f}, {30, 1.f}});
  check_points_near(b->numbers(rack_event::bend), {{20, 0.f}, {40, -1.f}});
  CHECK(a->received == events{{10, "on 60"}, {30, "cc 127"}});
  CHECK(b->received == events{{20, "on 60"}, {40, "cc 0"}});
}

TEST_CASE("The expression of a note in MIDI 2", "[note_rack][events]")
{
  rack_rig r;
  auto a = r.add_pad(36);
  auto b = r.add_pad(38);
  r.listen(*a, expressive);
  r.listen(*b, expressive);
  r.to_play
      = {m2(0x90, 36, 0, 0xFFFF0000u, 10), m2(0x90, 38, 0, 0xFFFF0000u, 10),
         m2(0x60, 36, 0, 0xFFFFFFFFu, 20), m2(0x00, 38, 74, 0xFFFFFFFFu, 30),
         m2(0xE0, 0, 0, 0x40000000u, 40),  m2(0xB0, 74, 0, 0x40000000u, 50)};
  r.run_to(512);
  check_points_near(a->numbers(rack_event::bend), {{10, 0.f}, {20, 1.f}, {40, 0.5f}});
  check_points_near(b->numbers(rack_event::bend), {{10, 0.f}, {40, -0.5f}});
  check_points_near(a->numbers(rack_event::slide), {{10, 0.5f}, {50, 0.25f}});
  check_points_near(b->numbers(rack_event::slide), {{10, 0.5f}, {30, 1.f}, {50, 0.25f}});
}

TEST_CASE("The expression of a note goes with it", "[note_rack][events]")
{
  rack_rig r;
  auto p = r.add_pad(36);
  r.listen(*p, expressive);
  SECTION("in MIDI 2")
  {
    r.to_play
        = {m2(0x91, 36, 0, 0xFFFF0000u, 10), m2(0x92, 36, 0, 0xFFFF0000u, 20),
           m2(0x62, 36, 0, 0xE0000000u, 30), m2(0x02, 36, 74, 0xFFFFFFFFu, 31),
           m2(0xA2, 36, 0, 0x80000000u, 32), m2(0x82, 36, 0, 0, 40),
           m2(0xE1, 0, 0, 0x80000000u, 50)};
    r.run_to(512);
    check_points_near(
        p->numbers(rack_event::bend),
        {{10, 0.f}, {20, 0.f}, {30, 0.75f}, {40, 0.f}, {50, 0.f}});
    check_points_near(
        p->numbers(rack_event::slide), {{10, 0.5f}, {20, 0.5f}, {31, 1.f}, {40, 0.5f}});
    check_points_near(
        p->numbers(rack_event::pressure), {{10, 0.f}, {20, 0.f}, {32, 0.5f}, {40, 0.f}});
  }
  SECTION("What came for one below is there when it is the last")
  {
    r.to_play
        = {m2(0x91, 36, 0, 0xFFFF0000u, 10), m2(0x92, 36, 0, 0xFFFF0000u, 20),
           m2(0x61, 36, 0, 0xFFFFFFFFu, 30), m2(0xA1, 36, 0, 0xFFFFFFFFu, 31),
           m2(0xB1, 74, 0, 0, 32),           m2(0x82, 36, 0, 0, 40)};
    r.run_to(512);
    check_points_near(p->numbers(rack_event::bend), {{10, 0.f}, {20, 0.f}, {40, 1.f}});
    check_points_near(
        p->numbers(rack_event::pressure), {{10, 0.f}, {20, 0.f}, {40, 1.f}});
    check_points_near(
        p->numbers(rack_event::slide), {{10, 0.5f}, {20, 0.5f}, {40, 0.f}});
  }
  SECTION("struck again, it starts from the middle")
  {
    r.to_play
        = {m2(0x91, 36, 0, 0xFFFF0000u, 10), m2(0x61, 36, 0, 0xFFFFFFFFu, 30),
           m2(0x91, 36, 0, 0xFFFF0000u, 40)};
    r.run_to(512);
    check_points_near(p->numbers(rack_event::bend), {{10, 0.f}, {30, 1.f}, {40, 0.f}});
  }
}

TEST_CASE("A flood of events keeps the state of the pad", "[note_rack][events]")
{
  rack_rig r;
  auto p = r.add_pad(36);
  r.listen(*p, {rack_event::gate, rack_event::pressure});
  r.to_play = {note(true, 36, 0)};
  for(int i = 1; i < 500; i++)
    r.to_play.push_back(m1(0xD0, i % 128, 0, i));
  for(int i = 0; i < 200; i++)
    r.to_play.push_back(note(true, 36, 500 + i));
  r.to_play.push_back(m1(0xD0, 127, 0, 710));
  r.to_play.push_back(note(false, 36, 720));
  r.run_to(512);
  CHECK(p->said[int(rack_event::pressure)].size() == 256);
  r.run_to(1024);
  CHECK(p->numbers(rack_event::pressure).back().second == 1.f);
  CHECK(p->numbers(rack_event::gate).back().second == 0.f);
}

TEST_CASE("note rack: the same at every buffer size", "[note_rack][buffers]")
{
  static constexpr int64_t end = 24000;
  const int size = GENERATE(1, 17, 37, 64, 480, 2048, 4096);
  const int seed = GENERATE(range(0, 12));
  INFO("buffers of " << size << ", seed " << seed);

  struct result
  {
    std::vector<double> sound;
    std::vector<event> notes, received;
    std::vector<std::pair<int64_t, float>> values;
  };
  const auto play = [&](int frames) {
    std::mt19937 random(seed);
    const auto pick = [&](int n) { return int(random() % n); };
    rack_rig r{frames};
    for(int i = 0; i < 4; i++)
    {
      auto p = r.add_pad(36 + pick(3));
      p->settings.toggled = pick(4) == 0;
      p->settings.cuts_itself = pick(3) == 0;
      p->settings.volume = 0.25f * (1 + pick(4));
      p->settings.sends = 60 + i;
      if(pick(2))
        p->settings.back_to = -1.f;
      for(int j = 0; j < 4; j++)
        if(j != i && pick(4) == 0)
          p->cuts.push_back(j);
    }
    r.update();
    // The volumes ramp in the first buffer
    for(int64_t t = 4096 + pick(300); t < end; t += pick(5) ? pick(1500) : pick(20))
    {
      const int pitch = 36 + pick(3);
      r.to_play.push_back(note(true, pitch, t));
      r.to_play.push_back(note(false, pitch, t + 1 + pick(2500)));
    }
    std::ranges::stable_sort(r.to_play, {}, [](auto& m) { return m.timestamp; });
    r.run_to(end);

    const auto sorted = [](auto heard) {
      std::erase_if(heard, [](auto& e) { return e.first >= end; });
      std::ranges::stable_sort(heard);
      return heard;
    };
    result res{r.heard, sorted(r.notes_heard), {}, sorted(r.values_heard)};
    res.sound.resize(end);
    for(auto& p : r.pads)
      res.received.insert(res.received.end(), p->received.begin(), p->received.end());
    res.received = sorted(std::move(res.received));
    return res;
  };
  auto heard = play(size), expected = play(512);
  // A pad that closes just after a buffer goes back in its last sample.
  if(size == 1)
    for(auto r : {&heard, &expected})
      std::erase_if(r->values, [](auto& v) { return v.second == -1.f; });
  CHECK(heard.notes == expected.notes);
  CHECK(heard.received == expected.received);
  CHECK(heard.values == expected.values);
  double worst = 0.;
  for(int64_t i = 0; i < end; i++)
    worst = std::max(worst, std::abs(heard.sound[i] - expected.sound[i]));
  CHECK(worst < 1e-6);
}

TEST_CASE("What shows the rack knows the notes that no pad has", "[note_rack]")
{
  rack_rig r;
  auto p = r.add_pad(36);
  p->settings.toggled = true;
  auto off = r.add_pad(40);
  off->enabled = false;
  r.update();
  const auto missed = [&](int pitch) {
    return bool(r.rack->unanswered[pitch / 32] >> (pitch % 32) & 1);
  };
  r.to_play
      = {note(true, 36, 100), note(false, 36, 200), note(true, 40, 200),
         note(true, 100, 300), note(false, 101, 300)};
  r.run_to(512);
  CHECK(missed(100));
  for(int pitch : {36, 40, 101})
    CHECK(!missed(pitch));
  CHECK(p->state->open);
  CHECK(p->state->held);

  // A pad with nothing in it plays nothing either
  r.add_pad(50)->graph = 0;
  r.update();
  r.to_play = {note(true, 36, 600), note(true, 50, 600)};
  r.run_to(1024);
  CHECK(missed(50));
  CHECK(!missed(36));
  CHECK(!p->state->open);
}
