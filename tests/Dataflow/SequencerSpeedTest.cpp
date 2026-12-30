// The effect sequencer and the note rack in an interval whose speed is anything:
// see SpeedTest.cpp.
#include "NoteRackRig.hpp"

#include <ossia/editor/expression/expression.hpp>
#include <ossia/editor/scenario/time_event.hpp>
#include <ossia/editor/scenario/time_interval.hpp>
#include <ossia/editor/scenario/time_process.hpp>
#include <ossia/editor/scenario/time_sync.hpp>
#include <ossia/math/safe_math.hpp>

#include <random>

namespace
{
//! Makes the requests of an interval played at any speed, at 6000 samples per
//! quarter as the rigs
struct player
{
  struct probe final : time_process
  {
    std::vector<token_request> tokens;
    void state(const token_request& tk) override { tokens.push_back(tk); }
    void offset_impl(ossia::time_value) override { }
    void transport_impl(ossia::time_value) override { }
  };
  std::shared_ptr<time_sync> start = std::make_shared<time_sync>();
  std::shared_ptr<time_sync> end = std::make_shared<time_sync>();
  std::shared_ptr<time_interval> itv;
  std::shared_ptr<probe> asked = std::make_shared<probe>();

  player()
  {
    const auto add = [](time_sync& s) {
      return *s.emplace(
          s.get_time_events().begin(), [](auto&&...) {},
          expressions::make_expression_true());
    };
    itv = time_interval::create(
        {}, *add(*start), *add(*end), ossia::time_value{1 << 30}, 0_tv, Infinite);
    itv->set_time_signature_map(
        time_signature_map{{ossia::time_value{}, time_signature{4, 4}}});
    itv->set_quarter_duration(4. * sixteenth);
    itv->add_time_process(asked);
    itv->start();
  }
  ~player()
  {
    itv->stop();
    itv->cleanup();
    start->cleanup();
    end->cleanup();
  }

  token_request play(double speed, int frames)
  {
    itv->set_speed(speed);
    asked->tokens.clear();
    token_request parent;
    parent.date = ossia::time_value{frames};
    parent.start_sample = 0;
    parent.length_sample = frames;
    itv->tick_offset(ossia::time_value{frames}, 0_tv, parent, 0, frames);
    REQUIRE(asked->tokens.size() == 1);
    return asked->tokens.front();
  }
  int64_t date() const { return itv->get_date().impl; }
};

struct any_speed
{
  std::mt19937_64 rng;
  double walk{1.};
  double held{1.};
  int left{};
  int mode{};

  double pick()
  {
    static constexpr double all[]{
        0.,  -0.,    1.,     1.,  1.,  1.,  -1.,   -1.,    0.5,  -0.5,  0.001, -0.001,
        5.,  -5.,    20.,    -20., 1000., -1000., 2.,   1e-9, 5e-324, -1e-310};
    return all[rng() % std::size(all)];
  }
  double next(const player& p, int frames)
  {
    if(left-- <= 0)
    {
      left = 1 + rng() % 12;
      mode = rng() % 6;
      held = pick();
    }
    switch(mode)
    {
      case 0:
        return pick();
      case 1:
        return walk = std::clamp(
                   walk + (double(rng() % 2001) - 1000.) / 1000., -3., 3.);
      case 2:
        return left % 2 ? 1. : -1.;
      case 3:
        return std::clamp(
            double(int64_t(rng() % 64) * sixteenth - p.date()) / frames, -1000., 1000.);
      default:
        return held;
    }
  }
};

//! As a document plays them
template <typename Rig>
void tick(Rig& r, const token_request& tk)
{
  const auto now = r.token();
  r.source->request(now);
  r.sink->request(now);
  r.grid->begin_gates();
  r.grid->request(tk);
  for(auto& n : r.nodes)
    n->request(tk);
  r.output->request(tk);
  for(std::size_t i = 0; i < r.fx.size(); i++)
  {
    request_gate scope{r.lanes[i]->gate};
    r.fx[i]->request(tk);
  }
  r.g->state(r.e);
  r.e.commit();
  r.date += r.frames;
}

std::vector<effect_pattern> patterns()
{
  std::vector<effect_pattern> res;
  res.push_back(pattern({steps("1-1-"), steps("-12-"), steps("1111")}));
  res[0].lanes[0].steps[2].ratchet = 4;
  res[0].lanes[0].steps[2].gate = 0.5f;
  res[0].lanes[1].steps[1].offset = 0.3f;
  res[0].lanes[2].steps[1].offset = -0.3f;
  res[0].lanes[2].division = 7;
  res.push_back(pattern({steps("1---1-1"), steps("1"), steps("-1-")}, 7));
  return res;
}
}

TEST_CASE("speeds: an effect sequencer of sound", "[speed][effects]")
{
  const auto seed = GENERATE(range(0, 60));
  CAPTURE(seed);
  const int size = std::array{32, 64, 512, 2048}[seed % 4];
  const bool parallel = seed % 8 >= 4;
  audio_rig r{patterns(), 3, parallel, size};
  const auto cut = std::array{lane_cut::both, lane_cut::output, lane_cut::input}[seed % 3];
  for(int i = 0; i < 3; i++)
  {
    r.lanes[i]->cut = cut;
    audio_rig::gain(*r.fx[i], 0.2 + 0.25 * i);
  }
  player p;
  any_speed s{.rng = std::mt19937_64{unsigned(seed)}};
  for(int i = 0; i < 300; i++)
  {
    // Another pattern counts from where it starts, which a seek does not tell
    if(seed % 2 && s.rng() % 20 == 0)
      r.grid->select_pattern(s.rng() % 2);
    tick(r, p.play(s.next(p, size), size));
  }
  double max = 0.;
  bool finite = true;
  for(double x : r.heard[0])
  {
    finite &= ossia::safe_isfinite(x);
    max = std::max(max, std::abs(x));
  }
  CHECK(finite);
  CHECK(max <= 0.6 * (parallel ? 3. : 1.));

  if(seed % 2)
    return;

  // Then as from a seek
  while(p.date() > 200 * sixteenth)
    tick(r, p.play(-20., size));
  const int bar = 16 * sixteenth;
  for(int n = 0; n < 2 * bar; n += size)
    tick(r, p.play(1., size));

  audio_rig o{patterns(), 3, parallel, size};
  for(int i = 0; i < 3; i++)
  {
    o.lanes[i]->cut = cut;
    audio_rig::gain(*o.fx[i], 0.2 + 0.25 * i);
  }
  o.date = r.date;
  player q;
  q.itv->transport(ossia::time_value{p.date()});
  o.grid->transport();
  const auto from = r.heard[0].size();
  for(int n = 0; n < bar; n += size)
  {
    tick(r, p.play(1., size));
    tick(o, q.play(1., size));
  }
  int differ = 0, first = -1;
  // Once the levels are where they go
  for(std::size_t i = 512; i < o.heard[0].size(); i++)
    if(std::abs(r.heard[0][from + i] - o.heard[0][i]) > 1e-3)
    {
      differ++;
      if(first < 0)
        first = int(i);
    }
  CAPTURE(first, p.date());
  CHECK(differ <= 200);
}

TEST_CASE("speeds: an effect sequencer of notes", "[speed][effects]")
{
  const auto seed = GENERATE(range(0, 60));
  CAPTURE(seed);
  const int size = std::array{32, 64, 512, 2048}[seed % 4];
  midi_rig r{patterns(), 3, seed % 8 >= 4, size};
  for(int i = 0; i < 3; i++)
    r.lanes[i]->cut
        = std::array{lane_cut::both, lane_cut::output, lane_cut::input}[(seed + i) % 3];
  player p;
  any_speed s{.rng = std::mt19937_64{unsigned(seed)}};
  for(int i = 0; i < 300; i++)
  {
    if(s.rng() % 3 == 0)
    {
      const int pitch = 60 + s.rng() % 4;
      const int64_t at = r.date + s.rng() % size;
      r.to_play.push_back(note(true, pitch, at));
      r.to_play.push_back(note(false, pitch, at + 1 + s.rng() % 5000));
    }
    const double speed = s.next(p, size);
    tick(r, p.play(speed, size));
  }
  r.to_play.push_back(cc(123, 0, r.date + 5000));
  for(int n = 0; n < 6000; n += size)
    tick(r, p.play(1., size));
  for(int n = 0; n < 4 * sixteenth * 4; n += size)
    tick(r, p.play(1., size));
  std::map<std::string, int> on;
  for(auto& [t, what] : r.heard)
  {
    if(what.starts_with("on "))
      on[what.substr(3)]++;
    else if(what.starts_with("off "))
      on[what.substr(4)] = 0;
  }
  for(auto& [pitch, n] : on)
  {
    CAPTURE(pitch);
    CHECK(n == 0);
  }
}

TEST_CASE("speeds: a note rack", "[speed][note_rack]")
{
  const auto seed = GENERATE(range(0, 60));
  CAPTURE(seed);
  const int size = std::array{32, 64, 512, 2048}[seed % 4];
  rack_rig r{size};
  for(int i = 0; i < 6; i++)
    r.add_pad(60 + i);
  r.pads[1]->settings.toggled = true;
  r.pads[2]->settings.takes_notes = false;
  r.pads[3]->cuts = {4};
  r.pads[4]->cuts = {3};
  r.pads[5]->settings.cuts_itself = true;
  r.update();
  player p;
  any_speed s{.rng = std::mt19937_64{unsigned(seed)}};
  const auto tick = [&](double speed) {
    const auto tk = p.play(speed, size);
    const auto now = [&] {
      token_request res{
          ossia::time_value{r.date},
          ossia::time_value{r.date + size},
          ossia::time_value{1 << 30},
          0_tv,
          1.,
          time_signature{4, 4},
          120.};
      return res;
    }();
    r.rack->begin_gates();
    r.source->request(now);
    r.rack->request(tk);
    for(auto& q : r.pads)
    {
      q->sound->request(tk);
      q->notes->request(tk);
      q->values->request(tk);
      for(auto& m : q->mixes)
        m->request(tk);
    }
    for(const node_ptr& n : {node_ptr{r.audio}, node_ptr{r.midi}, node_ptr{r.values}})
      n->request(now);
    r.g->state(r.e);
    r.e.commit();
    r.date += size;
  };
  for(int i = 0; i < 300; i++)
  {
    if(s.rng() % 3 == 0)
    {
      const int pitch = 60 + s.rng() % 6;
      const int64_t at = r.date + s.rng() % size;
      r.to_play.push_back(note(true, pitch, at));
      r.to_play.push_back(note(false, pitch, at + 1 + s.rng() % 5000));
    }
    tick(s.next(p, size));
  }
  double max = 0.;
  bool finite = true;
  for(double x : r.heard)
  {
    finite &= ossia::safe_isfinite(x);
    max = std::max(max, std::abs(x));
  }
  CHECK(finite);
  // A pad played again fades over what it plays
  CHECK(max <= 2 * 6 * 0.5);
  for(int n = 0; n < 6000; n += size)
    tick(1.);
  for(std::size_t i = 0; i < r.pads.size(); i++)
  {
    if(i == 1)
      continue;
    CAPTURE(i);
    CHECK(!r.pads[i]->state->held);
  }
}
