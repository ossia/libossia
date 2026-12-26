#pragma once

#include <ossia/detail/call_gate.hpp>
#include <ossia/detail/mutex.hpp>
#include <ossia/protocols/oscquery/oscquery_fwd.hpp>

#include <atomic>
#include <mutex>
#include <vector>

namespace ossia::oscquery_asio
{
class oscquery_mirror_asio_protocol;
struct oscquery_shared_async_state
{
  oscquery_mirror_asio_protocol& self;
  ossia::call_gate gate;
  std::atomic_bool host_info_received{};
  std::atomic_bool osc_streaming_wanted{};
  std::atomic_bool osc_streaming_requested{};
};

class OSSIA_EXPORT oscquery_mirror_asio_protocol final : public ossia::net::protocol_base
{
  struct osc_sender_impl;
  struct osc_receiver_impl;
  using async_state = oscquery_shared_async_state;

public:
  oscquery_mirror_asio_protocol(
      ossia::net::network_context_ptr ctx, std::string host,
      uint16_t local_osc_port = 0);
  ~oscquery_mirror_asio_protocol() override;

  bool pull(net::parameter_base&) override;
  std::future<void> pull_async(net::parameter_base&) override;
  void request(net::parameter_base&) override;
  bool push(const net::parameter_base&, const ossia::value& v) override;
  bool push_raw(const ossia::net::full_parameter_data& parameter_base) override;
  bool push_bundle(const std::vector<const ossia::net::parameter_base*>&) override;
  bool push_raw_bundle(const std::vector<ossia::net::full_parameter_data>&) override;
  bool observe(net::parameter_base&, bool) override;
  bool observe_quietly(net::parameter_base&, bool) override;
  bool update(net::node_base& b) override;
  bool echo_incoming_message(
      const ossia::net::message_origin_identifier& id,
      const ossia::net::parameter_base& addr, const value& val) override;

  std::future<void> update_async(net::node_base& b) override;

  void stop() override;
  void set_device(net::device_base& dev) override;
  ossia::net::device_base& get_device() const { return *m_device; }

  bool ws_connected() const noexcept { return m_hasWS; }
  bool osc_connected() const noexcept { return m_oscSender.load() != nullptr; }
  osc_sender_impl& osc_sender() const noexcept { return *m_oscSender.load(); }
  //! Any thread; nullptr until the server in use announced its UDP port
  osc_sender_impl* current_osc_sender() const noexcept { return m_oscSender.load(); }
  //! The WebSocket client in use, kept alive while the reference exists
  class ws_client_ref
  {
  public:
    explicit ws_client_ref(const oscquery_mirror_asio_protocol& p) noexcept
        : m_users{p.m_wsUsers}
    {
      m_users.fetch_add(1, std::memory_order_seq_cst);
      m_client = p.m_wsClient.load(std::memory_order_seq_cst);
    }
    ~ws_client_ref() { m_users.fetch_sub(1, std::memory_order_release); }
    ws_client_ref(const ws_client_ref&) = delete;
    ws_client_ref& operator=(const ws_client_ref&) = delete;

    explicit operator bool() const noexcept { return m_client; }
    ossia::net::websocket_client_interface* operator->() const noexcept
    {
      return m_client;
    }
    ossia::net::websocket_client_interface* get() const noexcept { return m_client; }

  private:
    std::atomic_int& m_users;
    ossia::net::websocket_client_interface* m_client{};
  };

  //! Any thread, without waiting
  ws_client_ref ws_client() const noexcept { return ws_client_ref{*this}; }

  //! Retired clients still kept for a reference that was taken before they were retired
  std::size_t spent_clients() const noexcept;

  /**
   * @brief Request a new node from the server
   * @param Parent of the new node
   * @param Data of the new node
   */
  void request_add_node(net::node_base&, const ossia::net::parameter_data&);

  /**
   * @brief Request a node removal from the server
   * @param Node to be removed
   */
  void request_remove_node(net::node_base&);

  /**
   * @brief Request a node renaming from the server
   * @param Node to be removed and new name
   */
  void request_rename_node(net::node_base& node, const std::string& new_name);

  /**
   * @brief Define behavior when a node is removed : mark it as zombie if true
   * (default), remove it otherwise.
   * @param zombie_on_removed
   */
  void set_zombie_on_remove(bool zombie_on_remove)
  {
    m_zombie_on_remove = zombie_on_remove;
  }

  /**
   * @brief Get zombie on removed move
   * @return
   */
  bool get_zombie_on_remove() const noexcept { return m_zombie_on_remove; }

  ossia::oscquery::host_info get_host_info() const noexcept;

  bool connected() const noexcept override { return m_hasWS; }
  void connect() override;

  void set_feedback(bool fb) override;
private:
  friend struct http_async_answer<async_state>;
  friend struct http_async_value_answer<async_state>;
  using http_async_request = ossia::oscquery_asio::http_async_request<async_state>;
  using http_async_value_request
      = ossia::oscquery_asio::http_async_value_request<async_state>;
  using http_async_answer = ossia::oscquery_asio::http_async_answer<async_state>;
  using http_async_value_answer
      = ossia::oscquery_asio::http_async_value_answer<async_state>;
  using connection_handler = std::weak_ptr<void>;

  void on_ws_connected();
  void on_ws_closed();
  void on_ws_failed();

  struct retired
  {
    std::vector<std::shared_ptr<async_state>> runs;
    std::vector<std::shared_ptr<osc_receiver_impl>> receivers;
    std::vector<std::unique_ptr<ossia::net::websocket_client_interface>> clients;
  };

  void init();

  void start_http();
  void start_websockets(const std::shared_ptr<async_state>& run);
  void start_osc() TS_REQUIRES(m_lifecycleMutex);

  std::shared_ptr<async_state> current_run() const;
  void release(retired r);
  void free_spent_clients();

  // Input
  bool on_text_message(async_state& run, const std::string& message);
  void on_host_info(async_state& run, ossia::oscquery::host_info info);
  void resolve_osc_host(async_state& run, ossia::oscquery::host_info info, std::string host);
  //! osc_address: the address the UDP sender sends to, empty without UDP
  void install_host_info(
      async_state& run, ossia::oscquery::host_info info, std::string osc_address);
  void request_osc_streaming(async_state& run);
  bool on_binary_ws_message(connection_handler hdl, const std::string& message);
  bool on_value_http_message(const std::string& address, const std::string& message);
  void on_osc_message(const oscpack::ReceivedMessage& m);
  void process_raw_osc_data(const char* data, std::size_t sz);

  // Output
  void http_send_message(const std::string& str);
  void http_send_message(const rapidjson::StringBuffer& str);

  void ws_send_message(const std::string& str);
  void ws_send_message(const rapidjson::StringBuffer& str);

  void on_nodeRenamed(const ossia::net::node_base& n, std::string oldname);

  ossia::net::network_context_ptr m_ctx;

  std::vector<std::unique_ptr<osc_sender_impl>> m_oscSenders TS_GUARDED_BY(m_hostInfoMutex);
  std::atomic<osc_sender_impl*> m_oscSender{};

  mutable ossia::mutex_t m_lifecycleMutex;
  std::shared_ptr<osc_receiver_impl> m_oscServer TS_GUARDED_BY(m_lifecycleMutex);
  std::unique_ptr<ossia::net::websocket_client_interface> m_websocketClient;
  std::atomic<ossia::net::websocket_client_interface*> m_wsClient{};
  mutable std::atomic_int m_wsUsers{};
  std::vector<std::unique_ptr<ossia::net::websocket_client_interface>>
      m_spentClients TS_GUARDED_BY(m_lifecycleMutex);
  std::shared_ptr<async_state> m_async_state TS_GUARDED_BY(m_lifecycleMutex);
  retired m_parked TS_GUARDED_BY(m_lifecycleMutex);
  bool m_stopped TS_GUARDED_BY(m_lifecycleMutex){};
  std::atomic_bool m_hasWS{};

  // Listening status of the local software
  net::listened_parameters m_listening;

  ossia::net::device_base* m_device{};

  std::promise<void> m_namespacePromise;

  std::string m_queryHost;
  std::string m_queryPort;
  std::string m_httpHost;
  std::atomic<uint16_t> m_osc_port{};
  uint16_t m_requested_osc_port{};

  std::unique_ptr<http_async_client_context> m_http;
  mutable ossia::mutex_t m_hostInfoMutex;
  ossia::oscquery::host_info m_host_info TS_GUARDED_BY(m_hostInfoMutex);

  ossia::net::message_origin_identifier m_id;
  std::atomic<bool> m_feedback{true};
  bool m_zombie_on_remove{true};
  enum
  {
    any_protocol,
    http,
    websockets,
    unsupported
  } m_protocol_to_use{any_protocol};
};
}
