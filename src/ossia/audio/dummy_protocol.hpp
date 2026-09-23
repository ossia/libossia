#pragma once
#include <ossia/audio/audio_engine.hpp>
#include <ossia/detail/thread.hpp>

#include <algorithm>
#include <thread>
#include <vector>

namespace ossia
{
class dummy_engine final : public audio_engine
{
  int effective_sample_rate{}, effective_buffer_size{};
  std::atomic_bool m_active;

public:
  //! Silent inputs and discarded outputs, so that a graph can be routed and
  //! metered without a sound card.
  dummy_engine(int rate, int bs, int inputs = 0, int outputs = 0)
  {
    effective_sample_rate = rate;
    effective_buffer_size = bs;
    effective_inputs = std::max(inputs, 0);
    effective_outputs = std::max(outputs, 0);

    m_inputs.resize(effective_inputs, std::vector<float>(bs));
    m_outputs.resize(effective_outputs, std::vector<float>(bs));
    for(auto& c : m_inputs)
      m_inputPtrs.push_back(c.data());
    for(auto& c : m_outputs)
      m_outputPtrs.push_back(c.data());

    setup_thread();
  }

  bool running() const override { return m_active; }

  void setup_thread()
  {
    m_active = true;
    int us_per_buffer
        = 1e6 * double(effective_buffer_size) / double(effective_sample_rate);

    auto started = std::make_shared<std::atomic_bool>(false);
    m_runThread = ossia::thread{[this, started, us_per_buffer] {
      while(!*started)
      {
        std::this_thread::yield();
      }
      std::atomic_thread_fence(std::memory_order_seq_cst);
      ossia::set_thread_name("ossia audio 0");
      ossia::set_thread_pinned(thread_type::Audio, 0);
      ossia::set_thread_realtime(m_runThread, 99);

      using clk = std::chrono::high_resolution_clock;

      clk::time_point start = clk::now();
      auto orig_start = start;
      auto end = start;
      uint64_t iter_total = 0;
      int64_t ns_total = 0;
      int64_t ns_delta = 0;
      while(m_active)
      {
        iter_total++;
        // TODO condition variables for the sleeping instead
        // linux :
        // https://stackoverflow.com/questions/24051863/how-to-implement-highly-accurate-timers-in-linux-userspace
        // win : https://stackoverflow.com/a/13413019/1495627
        // mac : https://stackoverflow.com/a/52905687/1495627
        // other: naive way
        // auto time_to_sleep = std::chrono::microseconds(us_per_buffer);
        // auto actual_next = start + time_to_sleep;
        auto now = start;
        auto elapsed = (now - orig_start);
        auto expected_next_elapsed = clk::duration(iter_total * us_per_buffer);
        // auto delta = expected_next_elapsed - elapsed;
        double delta_p = (expected_next_elapsed.count() - elapsed.count() / 1000.);
        if(delta_p > 0)
        {
          std::this_thread::sleep_for(std::chrono::microseconds((int)delta_p));
        }
        end = clk::now();
        tick_start();
        if(stop_processing)
        {
          start = clk::now();
          tick_clear();
          continue;
        }

        auto ns
            = std::chrono::duration_cast<std::chrono::nanoseconds>(end - start).count();
        ns += ns_delta;
        ns_total += ns;

        ns_delta = std::chrono::duration_cast<std::chrono::nanoseconds>(end - orig_start)
                       .count()
                   - ns_total;

        int samples = std::ceil(double(effective_sample_rate) * ns / 1e9);
        samples = std::min(samples, effective_buffer_size);
        if(samples < 0)
          samples = 0;

        ossia::audio_tick_state ts{
            m_inputPtrs.data(), m_outputPtrs.data(), effective_inputs,
            effective_outputs, (uint64_t)samples,    ns_total / 1e9};
        audio_tick(ts);

        start = clk::now();
        tick_end();
      }
    }};

    std::atomic_thread_fence(std::memory_order_seq_cst);

    *started = true;
  }

  void stop() override
  {
    audio_engine::stop();
    m_active = false;
    if(m_runThread.joinable())
      m_runThread.join();
  }

  ~dummy_engine() override { stop(); }

private:
  std::vector<std::vector<float>> m_inputs;
  std::vector<std::vector<float>> m_outputs;
  std::vector<float*> m_inputPtrs;
  std::vector<float*> m_outputPtrs;
  ossia::thread m_runThread;
};
}
