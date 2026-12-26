
#include <ossia/detail/config.hpp>
#include <ossia/network/http/http_client_request.hpp>

#include <boost/asio/buffers_iterator.hpp>
#include <boost/asio/io_context.hpp>
#include <boost/asio/ip/tcp.hpp>
#include <boost/asio/read.hpp>
#include <boost/asio/read_until.hpp>
#include <boost/asio/streambuf.hpp>
#include <boost/asio/write.hpp>

#include "include_catch.hpp"

#include <atomic>
#include <chrono>
#include <cstring>
#include <iostream>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

namespace asio = boost::asio;
using asio::ip::tcp;

// ---- Tiny embedded HTTP server for testing ----

struct http_test_server
{
  // What the server will send as response (set before accepting)
  std::string response;

  // What the server received from the client (readable after request completes)
  std::string received_request;

  std::atomic_bool ready{false};
  std::atomic_bool done{false};
  uint16_t port{0};

  asio::io_context ctx;
  tcp::acceptor acceptor{ctx};

  http_test_server() = default;

  void start()
  {
    // Bind to ephemeral port
    tcp::endpoint ep(tcp::v4(), 0);
    acceptor.open(ep.protocol());
    acceptor.set_option(tcp::acceptor::reuse_address(true));
    acceptor.bind(ep);
    acceptor.listen(1);
    port = acceptor.local_endpoint().port();
    ready = true;
  }

  // Accept one connection, read the request, send the response, close.
  void serve_one()
  {
    tcp::socket socket(ctx);
    acceptor.accept(socket);

    // Read request until we see the blank line ending headers
    asio::streambuf buf;
    asio::read_until(socket, buf, "\r\n\r\n");

    // Check if there's a Content-Length and read body
    std::string req_headers(
        asio::buffers_begin(buf.data()), asio::buffers_end(buf.data()));
    received_request = req_headers;

    auto cl_pos = req_headers.find("Content-Length: ");
    if(cl_pos != std::string::npos)
    {
      auto cl_end = req_headers.find("\r\n", cl_pos);
      int content_length
          = std::stoi(req_headers.substr(cl_pos + 16, cl_end - cl_pos - 16));

      // How much body is already in the buffer after headers
      auto header_end = req_headers.find("\r\n\r\n");
      int already_read = (int)req_headers.size() - (int)header_end - 4;
      int remaining = content_length - already_read;

      if(remaining > 0)
      {
        asio::streambuf body_buf;
        asio::read(socket, body_buf, asio::transfer_exactly(remaining));
        std::string body(
            asio::buffers_begin(body_buf.data()),
            asio::buffers_end(body_buf.data()));
        received_request += body;
      }
    }

    // Send response
    boost::system::error_code ec;
    asio::write(socket, asio::buffer(response), asio::transfer_all(), ec);
    socket.shutdown(tcp::socket::shutdown_both, ec);
    socket.close(ec);
    done = true;
  }

  void stop() { acceptor.close(); }
};

// Run the client request and block until it completes (or times out)
struct client_result
{
  int status{0};
  std::string body;
  std::string error;
  bool got_response{false};
  bool got_error{false};
};

struct test_answer
{
  static constexpr int reserve_expect = 65536;
  client_result* result;
  std::atomic_bool* finished;
  void operator()(auto& req, int status, std::string_view str)
  {
    result->status = status;
    result->body = std::string(str);
    result->got_response = true;
    *finished = true;
  }
};

struct test_error
{
  client_result* result;
  std::atomic_bool* finished;
  void operator()(auto& req, std::string_view msg)
  {
    result->error = std::string(msg);
    result->got_error = true;
    *finished = true;
  }
};

using test_request = ossia::net::http_client_request<test_answer, test_error>;

static client_result do_request(
    http_test_server& srv, std::string_view verb, std::string_view path,
    const std::vector<std::pair<std::string, std::string>>& headers = {},
    std::string_view body = {})
{
  client_result res;
  std::atomic_bool finished{false};

  asio::io_context client_ctx;
  auto host = "127.0.0.1";

  auto req = std::make_shared<test_request>(
      test_answer{&res, &finished}, test_error{&res, &finished}, client_ctx, verb,
      host, path, headers, body);

  req->resolve(host, std::to_string(srv.port));

  // Run server in a thread
  std::thread server_thread([&srv] { srv.serve_one(); });

  // Run client io_context (blocks until all async ops complete)
  client_ctx.run();

  server_thread.join();

  return res;
}

// ---- Helper to build standard HTTP responses ----

static std::string make_response(int status, const std::string& status_text,
    const std::string& body = {},
    const std::vector<std::pair<std::string, std::string>>& headers = {})
{
  std::string resp = "HTTP/1.1 " + std::to_string(status) + " " + status_text + "\r\n";
  bool has_content_length = false;
  for(auto& [k, v] : headers)
  {
    resp += k + ": " + v + "\r\n";
    if(k == "Content-Length")
      has_content_length = true;
  }
  if(!has_content_length)
    resp += "Content-Length: " + std::to_string(body.size()) + "\r\n";
  resp += "Connection: close\r\n";
  resp += "\r\n";
  resp += body;
  return resp;
}

// ===========================================================================
// Tests
// ===========================================================================

// ---- Basic GET ----

TEST_CASE("http_client_get_200", "http_client_get_200")
{
  http_test_server srv;
  srv.response = make_response(200, "OK", "hello world");
  srv.start();

  auto res = do_request(srv, "GET", "/test");

  REQUIRE(res.got_response);
  REQUIRE(!res.got_error);
  REQUIRE(res.status == 200);
  REQUIRE(res.body == "hello world");

  // Verify the server received a proper GET request
  REQUIRE(srv.received_request.find("GET /test HTTP/1.1") != std::string::npos);
  REQUIRE(srv.received_request.find("Host: 127.0.0.1") != std::string::npos);
  srv.stop();
}

TEST_CASE("http_client_get_with_path_and_query", "http_client_get_with_path_and_query")
{
  http_test_server srv;
  srv.response = make_response(200, "OK", "ok");
  srv.start();

  auto res = do_request(srv, "GET", "/api/search?q=hello&limit=10");

  REQUIRE(res.got_response);
  REQUIRE(res.status == 200);
  REQUIRE(srv.received_request.find("GET /api/search?q=hello&limit=10 HTTP/1.1")
          != std::string::npos);
  srv.stop();
}

// ---- Status codes ----

TEST_CASE("http_client_status_201", "http_client_status_201")
{
  http_test_server srv;
  srv.response = make_response(201, "Created", R"({"id":42})");
  srv.start();

  auto res = do_request(srv, "POST", "/resource");
  REQUIRE(res.got_response);
  REQUIRE(res.status == 201);
  REQUIRE(res.body == R"({"id":42})");
  srv.stop();
}

TEST_CASE("http_client_status_204", "http_client_status_204")
{
  http_test_server srv;
  srv.response = make_response(204, "No Content");
  srv.start();

  auto res = do_request(srv, "DELETE", "/resource/1");
  REQUIRE(res.got_response);
  REQUIRE(res.status == 204);
  REQUIRE(res.body.empty());
  srv.stop();
}

TEST_CASE("http_client_status_400", "http_client_status_400")
{
  http_test_server srv;
  srv.response = make_response(400, "Bad Request", "invalid input");
  srv.start();

  auto res = do_request(srv, "POST", "/data");
  REQUIRE(res.got_response);
  REQUIRE(res.status == 400);
  REQUIRE(res.body == "invalid input");
  srv.stop();
}

TEST_CASE("http_client_status_401", "http_client_status_401")
{
  http_test_server srv;
  srv.response = make_response(401, "Unauthorized", "not authenticated");
  srv.start();

  auto res = do_request(srv, "GET", "/protected");
  REQUIRE(res.got_response);
  REQUIRE(res.status == 401);
  srv.stop();
}

TEST_CASE("http_client_status_404", "http_client_status_404")
{
  http_test_server srv;
  srv.response = make_response(404, "Not Found", "no such resource");
  srv.start();

  auto res = do_request(srv, "GET", "/nonexistent");
  REQUIRE(res.got_response);
  REQUIRE(res.status == 404);
  srv.stop();
}

TEST_CASE("http_client_status_500", "http_client_status_500")
{
  http_test_server srv;
  srv.response = make_response(500, "Internal Server Error", "oops");
  srv.start();

  auto res = do_request(srv, "GET", "/broken");
  REQUIRE(res.got_response);
  REQUIRE(res.status == 500);
  srv.stop();
}

// ---- POST with JSON body ----

TEST_CASE("http_client_post_json", "http_client_post_json")
{
  http_test_server srv;
  srv.response = make_response(200, "OK", R"({"status":"ok"})");
  srv.start();

  std::string json_body = R"({"action":"start","num":1})";

  auto res = do_request(
      srv, "POST", "/api/timeline",
      {{"Content-Type", "application/json"}},
      json_body);

  REQUIRE(res.got_response);
  REQUIRE(res.status == 200);
  REQUIRE(res.body == R"({"status":"ok"})");

  // Verify server received correct verb, headers, and body
  REQUIRE(srv.received_request.find("POST /api/timeline HTTP/1.1") != std::string::npos);
  REQUIRE(srv.received_request.find("Content-Type: application/json") != std::string::npos);
  REQUIRE(srv.received_request.find("Content-Length: " + std::to_string(json_body.size()))
          != std::string::npos);
  REQUIRE(srv.received_request.find(json_body) != std::string::npos);
  srv.stop();
}

// ---- PUT ----

TEST_CASE("http_client_put", "http_client_put")
{
  http_test_server srv;
  srv.response = make_response(200, "OK", "updated");
  srv.start();

  auto res = do_request(
      srv, "PUT", "/api/resource/42",
      {{"Content-Type", "application/json"}},
      R"({"name":"new"})");

  REQUIRE(res.got_response);
  REQUIRE(res.status == 200);
  REQUIRE(srv.received_request.find("PUT /api/resource/42 HTTP/1.1") != std::string::npos);
  REQUIRE(srv.received_request.find(R"({"name":"new"})") != std::string::npos);
  srv.stop();
}

// ---- DELETE ----

TEST_CASE("http_client_delete", "http_client_delete")
{
  http_test_server srv;
  srv.response = make_response(204, "No Content");
  srv.start();

  auto res = do_request(srv, "DELETE", "/api/resource/42");

  REQUIRE(res.got_response);
  REQUIRE(res.status == 204);
  REQUIRE(srv.received_request.find("DELETE /api/resource/42 HTTP/1.1")
          != std::string::npos);
  srv.stop();
}

// ---- PATCH ----

TEST_CASE("http_client_patch", "http_client_patch")
{
  http_test_server srv;
  srv.response = make_response(200, "OK", "patched");
  srv.start();

  auto res = do_request(
      srv, "PATCH", "/api/item/7",
      {{"Content-Type", "application/json"}},
      R"({"level":0.5})");

  REQUIRE(res.got_response);
  REQUIRE(res.status == 200);
  REQUIRE(srv.received_request.find("PATCH /api/item/7 HTTP/1.1") != std::string::npos);
  srv.stop();
}

// ---- HEAD ----

TEST_CASE("http_client_head", "http_client_head")
{
  http_test_server srv;
  // HEAD response has Content-Length but no body
  srv.response
      = "HTTP/1.1 200 OK\r\n"
        "Content-Length: 42\r\n"
        "Connection: close\r\n"
        "\r\n";
  srv.start();

  auto res = do_request(srv, "HEAD", "/check");

  REQUIRE(res.got_response);
  REQUIRE(res.status == 200);
  REQUIRE(srv.received_request.find("HEAD /check HTTP/1.1") != std::string::npos);
  srv.stop();
}

// ---- Custom headers ----

TEST_CASE("http_client_bearer_auth", "http_client_bearer_auth")
{
  http_test_server srv;
  srv.response = make_response(200, "OK", "secret data");
  srv.start();

  auto res = do_request(
      srv, "GET", "/protected",
      {{"Authorization", "Bearer my-token-123"},
       {"Accept", "application/json"}});

  REQUIRE(res.got_response);
  REQUIRE(res.status == 200);
  REQUIRE(res.body == "secret data");
  REQUIRE(srv.received_request.find("Authorization: Bearer my-token-123")
          != std::string::npos);
  REQUIRE(srv.received_request.find("Accept: application/json") != std::string::npos);
  // User-supplied Accept should replace the default
  // Check there's no duplicate "Accept: */*"
  auto first_accept = srv.received_request.find("Accept:");
  auto second_accept = srv.received_request.find("Accept:", first_accept + 1);
  REQUIRE(second_accept == std::string::npos);
  srv.stop();
}

TEST_CASE("http_client_custom_content_type", "http_client_custom_content_type")
{
  http_test_server srv;
  srv.response = make_response(200, "OK", "ok");
  srv.start();

  auto res = do_request(
      srv, "POST", "/form",
      {{"Content-Type", "application/x-www-form-urlencoded"}},
      "grant_type=client_credentials&client_id=app");

  REQUIRE(res.got_response);
  REQUIRE(srv.received_request.find("Content-Type: application/x-www-form-urlencoded")
          != std::string::npos);
  REQUIRE(srv.received_request.find("grant_type=client_credentials") != std::string::npos);
  srv.stop();
}

TEST_CASE("http_client_multiple_custom_headers", "http_client_multiple_custom_headers")
{
  http_test_server srv;
  srv.response = make_response(200, "OK", "ok");
  srv.start();

  auto res = do_request(
      srv, "GET", "/api",
      {{"X-Api-Key", "abc123"},
       {"X-Request-Id", "req-456"},
       {"Accept-Language", "en-US"}});

  REQUIRE(res.got_response);
  REQUIRE(srv.received_request.find("X-Api-Key: abc123") != std::string::npos);
  REQUIRE(srv.received_request.find("X-Request-Id: req-456") != std::string::npos);
  REQUIRE(srv.received_request.find("Accept-Language: en-US") != std::string::npos);
  srv.stop();
}

// ---- Default headers ----

TEST_CASE("http_client_default_headers", "http_client_default_headers")
{
  http_test_server srv;
  srv.response = make_response(200, "OK", "ok");
  srv.start();

  // No custom headers — defaults should be present
  auto res = do_request(srv, "GET", "/");

  REQUIRE(res.got_response);
  REQUIRE(srv.received_request.find("Accept: */*") != std::string::npos);
  REQUIRE(srv.received_request.find("Connection: close") != std::string::npos);
  REQUIRE(srv.received_request.find("Host: 127.0.0.1") != std::string::npos);
  srv.stop();
}

TEST_CASE("http_client_auto_content_length", "http_client_auto_content_length")
{
  http_test_server srv;
  srv.response = make_response(200, "OK", "ok");
  srv.start();

  std::string body = "12345";
  auto res = do_request(srv, "POST", "/", {}, body);

  REQUIRE(res.got_response);
  REQUIRE(srv.received_request.find("Content-Length: 5") != std::string::npos);
  srv.stop();
}

// ---- Large body ----

TEST_CASE("http_client_large_response", "http_client_large_response")
{
  http_test_server srv;
  std::string large_body(100000, 'X');
  srv.response = make_response(200, "OK", large_body);
  srv.start();

  auto res = do_request(srv, "GET", "/large");

  REQUIRE(res.got_response);
  REQUIRE(res.status == 200);
  REQUIRE(res.body.size() == 100000);
  REQUIRE(res.body == large_body);
  srv.stop();
}

TEST_CASE("http_client_large_post", "http_client_large_post")
{
  http_test_server srv;
  srv.response = make_response(200, "OK", "received");
  srv.start();

  std::string large_body(50000, 'A');
  auto res = do_request(
      srv, "POST", "/upload",
      {{"Content-Type", "application/octet-stream"}},
      large_body);

  REQUIRE(res.got_response);
  REQUIRE(res.status == 200);
  REQUIRE(srv.received_request.find(large_body) != std::string::npos);
  srv.stop();
}

// ---- Empty body responses ----

TEST_CASE("http_client_empty_body", "http_client_empty_body")
{
  http_test_server srv;
  srv.response = make_response(200, "OK", "");
  srv.start();

  auto res = do_request(srv, "GET", "/empty");

  REQUIRE(res.got_response);
  REQUIRE(res.status == 200);
  REQUIRE(res.body.empty());
  srv.stop();
}

// ---- No Content-Length (read until EOF) ----

TEST_CASE("http_client_no_content_length", "http_client_no_content_length")
{
  http_test_server srv;
  // Response without Content-Length — client reads until EOF
  srv.response
      = "HTTP/1.1 200 OK\r\n"
        "Connection: close\r\n"
        "\r\n"
        "streamed data here";
  srv.start();

  auto res = do_request(srv, "GET", "/stream");

  REQUIRE(res.got_response);
  REQUIRE(res.status == 200);
  REQUIRE(res.body == "streamed data here");
  srv.stop();
}

// ---- Chunked transfer encoding ----

TEST_CASE("http_client_chunked", "http_client_chunked")
{
  // A server that streams its reply (an OSCQuery server that does not know
  // the size of its tree in advance): the body comes in chunks, each with its
  // size in hexadecimal, and the client must give the body alone
  http_test_server srv;
  srv.response
      = "HTTP/1.1 200 OK\r\n"
        "Content-Type: application/json\r\n"
        "Transfer-Encoding: chunked\r\n"
        "Connection: close\r\n"
        "\r\n"
        "e\r\n"
        "{\"FULL_PATH\":\"\r\n"
        "1c\r\n"
        "/\",\"CONTENTS\":{},\"ACCESS\":0}\r\n"
        "0\r\n"
        "\r\n";
  srv.start();

  auto res = do_request(srv, "GET", "/");

  REQUIRE(res.got_response);
  REQUIRE(res.status == 200);
  REQUIRE(res.body == R"({"FULL_PATH":"/","CONTENTS":{},"ACCESS":0})");
  srv.stop();
}

// ---- Connection refused ----

TEST_CASE("http_client_connection_refused", "http_client_connection_refused")
{
  client_result res;
  std::atomic_bool finished{false};

  asio::io_context client_ctx;

  // Connect to a port where nothing is listening
  auto req = std::make_shared<test_request>(
      test_answer{&res, &finished}, test_error{&res, &finished}, client_ctx, "GET",
      "127.0.0.1", "/",
      std::vector<std::pair<std::string, std::string>>{}, "");

  req->resolve("127.0.0.1", "19999");

  client_ctx.run();

  REQUIRE(res.got_error);
  REQUIRE(!res.got_response);
  REQUIRE(!res.error.empty());
}

// ---- Path with spaces (URL encoding) ----

TEST_CASE("http_client_path_space_encoding", "http_client_path_space_encoding")
{
  http_test_server srv;
  srv.response = make_response(200, "OK", "ok");
  srv.start();

  auto res = do_request(srv, "GET", "/path with spaces/file name");

  REQUIRE(res.got_response);
  REQUIRE(srv.received_request.find("GET /path%20with%20spaces/file%20name HTTP/1.1")
          != std::string::npos);
  srv.stop();
}

// ---- No body on GET (no Content-Length header sent) ----

TEST_CASE("http_client_get_no_body_header", "http_client_get_no_body_header")
{
  http_test_server srv;
  srv.response = make_response(200, "OK", "ok");
  srv.start();

  auto res = do_request(srv, "GET", "/");

  REQUIRE(res.got_response);
  // GET without body should NOT have Content-Length or Content-Type
  REQUIRE(srv.received_request.find("Content-Length") == std::string::npos);
  REQUIRE(srv.received_request.find("Content-Type") == std::string::npos);
  srv.stop();
}

// ---- POST with empty body ----

TEST_CASE("http_client_post_empty_body", "http_client_post_empty_body")
{
  http_test_server srv;
  srv.response = make_response(200, "OK", "ok");
  srv.start();

  auto res = do_request(srv, "POST", "/empty-post", {}, "");

  REQUIRE(res.got_response);
  REQUIRE(res.status == 200);
  // Empty body: no Content-Length should be added
  REQUIRE(srv.received_request.find("POST /empty-post HTTP/1.1") != std::string::npos);
  srv.stop();
}

// ---- Response framing and request semantics, with a deadline ----

#include <ossia/network/http/http_client.hpp>

namespace
{
struct framing_server
{
  std::string response;
  bool hold_open{};
  bool byte_by_byte{};
  std::string received_request;
  asio::io_context ctx;
  tcp::acceptor acceptor{ctx, tcp::endpoint{asio::ip::address_v4::loopback(), 0}};
  uint16_t port{acceptor.local_endpoint().port()};
  std::thread thread;

  void start()
  {
    thread = std::thread{[this] {
      boost::system::error_code ec;
      tcp::socket socket(ctx);
      acceptor.accept(socket, ec);
      if(ec)
        return;
      asio::streambuf buf;
      asio::read_until(socket, buf, "\r\n\r\n", ec);
      received_request.assign(
          asio::buffers_begin(buf.data()), asio::buffers_end(buf.data()));
      if(byte_by_byte)
      {
        socket.set_option(tcp::no_delay(true), ec);
        for(std::size_t i = 0; i < response.size() && !ec; i++)
        {
          asio::write(socket, asio::buffer(response.data() + i, 1), ec);
          std::this_thread::sleep_for(std::chrono::microseconds(50));
        }
      }
      else
      {
        asio::write(socket, asio::buffer(response), ec);
      }
      if(hold_open)
      {
        char c;
        while(!ec)
          socket.read_some(asio::buffer(&c, 1), ec);
      }
      socket.shutdown(tcp::socket::shutdown_both, ec);
      socket.close(ec);
    }};
  }

  void join()
  {
    boost::system::error_code ec;
    tcp::socket wake(ctx);
    wake.connect(acceptor.local_endpoint(), ec);
    thread.join();
  }
};

struct target_error
{
  client_result* result;
  std::atomic_bool* finished;
  std::string* target;
  void operator()(auto& req, std::string_view msg)
  {
    result->error = std::string(msg);
    result->got_error = true;
    *target = req.target();
    *finished = true;
  }
};

struct framing_result : client_result
{
  std::string target;
  bool finished{};
};

framing_result request_with_deadline(
    framing_server& srv, std::string_view verb, std::string_view path,
    const std::vector<std::pair<std::string, std::string>>& headers = {},
    std::string_view body = {})
{
  framing_result res;
  std::atomic_bool finished{false};
  asio::io_context client_ctx;
  using request = ossia::net::http_client_request<test_answer, target_error>;
  auto req = std::make_shared<request>(
      test_answer{&res, &finished}, target_error{&res, &finished, &res.target},
      client_ctx, verb, "127.0.0.1", path, headers, body);
  srv.start();
  req->resolve("127.0.0.1", std::to_string(srv.port));
  const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(10);
  while(!finished && std::chrono::steady_clock::now() < deadline)
    client_ctx.run_one_for(std::chrono::milliseconds(50));
  res.finished = finished;
  req->close();
  srv.join();
  return res;
}

struct get_answer
{
  static constexpr int reserve_expect = 65536;
  client_result* result;
  std::atomic_bool* finished;
  void operator()(auto& req, std::string_view body)
  {
    result->body = std::string(body);
    result->got_response = true;
    *finished = true;
  }
};

struct get_error
{
  client_result* result;
  std::atomic_bool* finished;
  void operator()(auto& req)
  {
    result->got_error = true;
    *finished = true;
  }
};

framing_result get_with_deadline(framing_server& srv, std::string_view verb = "GET")
{
  framing_result res;
  std::atomic_bool finished{false};
  asio::io_context client_ctx;
  using request = ossia::net::http_get_request<get_answer, get_error>;
  auto req = std::make_shared<request>(
      get_answer{&res, &finished}, get_error{&res, &finished}, client_ctx,
      "127.0.0.1", "/", verb);
  srv.start();
  req->resolve("127.0.0.1", std::to_string(srv.port));
  const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(10);
  while(!finished && std::chrono::steady_clock::now() < deadline)
    client_ctx.run_one_for(std::chrono::milliseconds(50));
  res.finished = finished;
  req->close();
  srv.join();
  return res;
}

const std::string chunked_tree
    = "HTTP/1.1 200 OK\r\n"
      "Content-Type: application/json\r\n"
      "Transfer-Encoding: chunked\r\n"
      "Connection: close\r\n"
      "\r\n"
      "e\r\n"
      "{\"FULL_PATH\":\"\r\n"
      "1c\r\n"
      "/\",\"CONTENTS\":{},\"ACCESS\":0}\r\n"
      "0\r\n"
      "\r\n";
}

TEST_CASE("http_client_verbs_verbatim", "http_client_verbs_verbatim")
{
  for(std::string verb : {"GET", "POST", "PUT", "DELETE", "QUERY", "REPORTX", "purge"})
  {
    framing_server srv;
    srv.response = make_response(200, "OK", "ok");
    auto res = request_with_deadline(srv, verb, "/x");
    INFO(verb << ": " << srv.received_request);
    REQUIRE(res.got_response);
    REQUIRE(res.status == 200);
    REQUIRE(res.body == "ok");
    REQUIRE(srv.received_request.starts_with(verb + " /x HTTP/1.1\r\n"));
  }
}

TEST_CASE("http_client_head_any_case", "http_client_head_any_case")
{
  for(std::string verb : {"HEAD", "head", "Head"})
  {
    framing_server srv;
    srv.hold_open = true;
    srv.response = "HTTP/1.1 200 OK\r\nContent-Length: 100\r\n\r\n";
    auto res = request_with_deadline(srv, verb, "/x");
    INFO(verb);
    REQUIRE(res.finished);
    REQUIRE(res.got_response);
    REQUIRE(res.status == 200);
    REQUIRE(res.body.empty());
    REQUIRE(srv.received_request.starts_with(verb + " /x HTTP/1.1\r\n"));
  }
}

TEST_CASE("http_client_interim_then_final", "http_client_interim_then_final")
{
  for(std::string interim :
      {"HTTP/1.1 100 Continue\r\n\r\n",
       "HTTP/1.1 103 Early Hints\r\nLink: </a>\r\n\r\n"
       "HTTP/1.1 100 Continue\r\n\r\n"})
  {
    framing_server srv;
    srv.response = interim + "HTTP/1.1 200 OK\r\nContent-Length: 2\r\n\r\nok";
    auto res = request_with_deadline(srv, "POST", "/", {}, "x");
    REQUIRE(res.got_response);
    REQUIRE(res.status == 200);
    REQUIRE(res.body == "ok");

    framing_server srv2;
    srv2.response = srv.response;
    auto get = get_with_deadline(srv2);
    REQUIRE(get.got_response);
    REQUIRE(get.body == "ok");
  }
}

TEST_CASE("http_client_no_response_is_an_error", "http_client_no_response_is_an_error")
{
  for(std::string response : {"", "HTTP/1.1 200 OK\r\nContent-Le", "garbage\r\n\r\n"})
  {
    framing_server srv;
    srv.response = response;
    auto res = request_with_deadline(srv, "GET", "/nothing");
    INFO(response);
    REQUIRE(res.finished);
    REQUIRE(res.got_error);
    REQUIRE(!res.got_response);
    REQUIRE(res.target == "127.0.0.1:" + std::to_string(srv.port) + "/nothing");

    framing_server srv2;
    srv2.response = response;
    auto get = get_with_deadline(srv2);
    REQUIRE(get.finished);
    REQUIRE(get.got_error);
    REQUIRE(!get.got_response);
  }
}

TEST_CASE("http_client_truncated_body_is_an_error", "http_client_truncated_body_is_an_error")
{
  framing_server srv;
  srv.response = "HTTP/1.1 200 OK\r\nContent-Length: 10\r\n\r\nabc";
  auto res = request_with_deadline(srv, "GET", "/short");
  REQUIRE(res.got_error);
  REQUIRE(!res.got_response);
  REQUIRE(res.target == "127.0.0.1:" + std::to_string(srv.port) + "/short");
}

TEST_CASE("http_get_request_chunked", "http_get_request_chunked")
{
  framing_server srv;
  srv.response = chunked_tree;
  auto res = get_with_deadline(srv);
  REQUIRE(res.got_response);
  REQUIRE(res.body == R"({"FULL_PATH":"/","CONTENTS":{},"ACCESS":0})");
}

TEST_CASE("http_client_chunked_framing", "http_client_chunked_framing")
{
  SECTION("lowercase header, extensions, trailers, kept open")
  {
    framing_server srv;
    srv.hold_open = true;
    srv.response
        = "HTTP/1.1 200 OK\r\n"
          "transfer-encoding: chunked\r\n"
          "\r\n"
          "3;name=value\r\n"
          "abc\r\n"
          "A\r\n"
          "0123456789\r\n"
          "0\r\n"
          "X-Trailer: yes\r\n"
          "\r\n";
    auto res = request_with_deadline(srv, "GET", "/");
    REQUIRE(res.finished);
    REQUIRE(res.got_response);
    REQUIRE(res.body == "abc0123456789");
  }
  SECTION("large chunk")
  {
    framing_server srv;
    srv.response = "HTTP/1.1 200 OK\r\nTransfer-Encoding: chunked\r\n\r\n900000\r\n"
                   + std::string(0x900000, 'a') + "\r\n0\r\n\r\n";
    auto res = get_with_deadline(srv);
    REQUIRE(res.got_response);
    REQUIRE(res.body.size() == 0x900000);
    REQUIRE(res.body.find_first_not_of('a') == std::string::npos);
  }
  SECTION("closed inside a chunk")
  {
    framing_server srv;
    srv.response = "HTTP/1.1 200 OK\r\nTransfer-Encoding: chunked\r\n\r\n10\r\nabc";
    auto res = request_with_deadline(srv, "GET", "/cut");
    REQUIRE(res.finished);
    REQUIRE(res.got_error);
    REQUIRE(!res.got_response);
  }
}

TEST_CASE("http_client_header_names_any_case", "http_client_header_names_any_case")
{
  SECTION("response content-length")
  {
    framing_server srv;
    srv.hold_open = true;
    srv.response = "HTTP/1.1 200 OK\r\ncontent-length: 2\r\n\r\nok";
    auto res = request_with_deadline(srv, "GET", "/");
    REQUIRE(res.finished);
    REQUIRE(res.got_response);
    REQUIRE(res.body == "ok");
  }
  SECTION("request content-type")
  {
    framing_server srv;
    srv.response = make_response(200, "OK", "ok");
    auto res = request_with_deadline(
        srv, "POST", "/", {{"content-type", "text/plain"}}, "x");
    INFO(srv.received_request);
    REQUIRE(res.got_response);
    REQUIRE(srv.received_request.find("content-type: text/plain") != std::string::npos);
    REQUIRE(srv.received_request.find("application/octet-stream") == std::string::npos);
  }
}

TEST_CASE("http_host_brackets_only_ipv6_literals", "http_host_brackets_only_ipv6_literals")
{
  using ossia::net::http_host;
  CHECK(http_host("127.0.0.1") == "127.0.0.1");
  CHECK(http_host("127.0.0.1:8080") == "127.0.0.1:8080");
  CHECK(http_host("example.org") == "example.org");
  CHECK(http_host("example.org:8080") == "example.org:8080");
  CHECK(http_host("::1") == "[::1]");
  CHECK(http_host("fe80::1%25eth0") == "[fe80::1%25eth0]");
  CHECK(http_host("2001:db8::8:800:200c:417a") == "[2001:db8::8:800:200c:417a]");
  CHECK(http_host("[::1]") == "[::1]");
  CHECK(http_host("[::1]:8080") == "[::1]:8080");
}

TEST_CASE("http_client_host_header_is_the_callers_authority", "http_client_host_header_is_the_callers_authority")
{
  // "{}" stands for the port of the server
  auto check = [](std::string host, std::string expected) {
    framing_server srv;
    srv.response = make_response(200, "OK", "ok");
    framing_result res;
    std::atomic_bool finished{false};
    asio::io_context ctx;
    using request = ossia::net::http_client_request<test_answer, target_error>;
    const auto port = std::to_string(srv.port);
    for(auto* s : {&host, &expected})
      if(auto i = s->find("{}"); i != std::string::npos)
        s->replace(i, 2, port);
    auto req = std::make_shared<request>(
        test_answer{&res, &finished}, target_error{&res, &finished, &res.target}, ctx,
        "GET", host, "/x");
    srv.start();
    req->resolve("127.0.0.1", port);
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(10);
    while(!finished && std::chrono::steady_clock::now() < deadline)
      ctx.run_one_for(std::chrono::milliseconds(50));
    req->close();
    srv.join();
    INFO(host << " -> " << srv.received_request);
    REQUIRE(res.got_response);
    CHECK(
        srv.received_request.find("\r\nHost: " + expected + "\r\n") != std::string::npos);
  };

  // The QML overloads: the authority, with a non-default port
  check("127.0.0.1:{}", "127.0.0.1:{}");
  check("localhost:{}", "localhost:{}");
  check("[::1]:{}", "[::1]:{}");
  // The OSCQuery mirrors: a bare host
  check("127.0.0.1", "127.0.0.1");
  check("localhost", "localhost");
  check("::1", "[::1]");
}

TEST_CASE("http_get_request_host_header", "http_get_request_host_header")
{
  for(auto [host, expected] :
      {std::pair<std::string, std::string>{"127.0.0.1", "127.0.0.1"},
       {"::1", "[::1]"},
       {"localhost", "localhost"}})
  {
    framing_server srv;
    srv.response = make_response(200, "OK", "ok");
    framing_result res;
    std::atomic_bool finished{false};
    asio::io_context ctx;
    using request = ossia::net::http_get_request<get_answer, get_error>;
    request req{get_answer{&res, &finished}, get_error{&res, &finished}, ctx, host, "/"};
    srv.start();
    req.resolve("127.0.0.1", std::to_string(srv.port));
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(10);
    while(!finished && std::chrono::steady_clock::now() < deadline)
      ctx.run_one_for(std::chrono::milliseconds(50));
    req.close();
    srv.join();
    INFO(srv.received_request);
    REQUIRE(res.got_response);
    CHECK(
        srv.received_request.find("\r\nHost: " + expected + "\r\n") != std::string::npos);
  }
}

TEST_CASE("http_client_chunk_size_is_bounded", "http_client_chunk_size_is_bounded")
{
  for(std::string size :
      {"FFFFFFFFFFFFFFFF", "FFFFFFFFFFFFFFFE", "FFFFFFFFFFFFFFFD", "10000000000000000",
       "40000000"})
  {
    framing_server srv;
    srv.hold_open = true;
    srv.response = "HTTP/1.1 200 OK\r\nTransfer-Encoding: chunked\r\n\r\n" + size
                   + "\r\nabcdefgh\r\n0\r\n\r\n";
    auto res = request_with_deadline(srv, "GET", "/");
    INFO(size << ": " << res.body);
    REQUIRE(res.finished);
    CHECK(res.got_error);
    CHECK(!res.got_response);

    framing_server srv2;
    srv2.hold_open = true;
    srv2.response = srv.response;
    auto get = get_with_deadline(srv2);
    REQUIRE(get.finished);
    CHECK(get.got_error);
    CHECK(!get.got_response);
  }
}

TEST_CASE("http_client_lines_and_bodies_are_bounded", "http_client_lines_and_bodies_are_bounded")
{
  const std::string long_line(70 * 1024, 'a');
  const std::string zeros(70 * 1024, '0');
  for(std::string response :
      {"HTTP/1.1 200 " + long_line + "\r\n\r\n",
       "HTTP/1.1 200 OK\r\nX-Long: " + long_line + "\r\n\r\n",
       "HTTP/1.1 200 OK\r\nX-Endless: " + long_line,
       "HTTP/1.1 200 OK\r\nTransfer-Encoding: chunked\r\n\r\n" + zeros
           + "3\r\nabc\r\n0\r\n\r\n",
       std::string("HTTP/1.1 200 OK\r\nContent-Length: 300000000\r\n\r\nabc"),
       std::string("HTTP/1.1 200 OK\r\nContent-Length: 3000000000\r\n\r\nabc"),
       std::string("HTTP/1.1 200 OK\r\nContent-Length: 18446744073709551615\r\n\r\nabc"),
       std::string("HTTP/1.1 200 OK\r\nContent-Length: 99999999999999999999\r\n\r\nabc")})
  {
    framing_server srv;
    srv.hold_open = true;
    srv.response = response;
    auto res = request_with_deadline(srv, "GET", "/");
    INFO(response.substr(0, 40));
    REQUIRE(res.finished);
    CHECK(res.got_error);
    CHECK(!res.got_response);
  }

  for(std::string size : {"3000000000", "99999999999999999999"})
  {
    framing_server srv;
    srv.hold_open = true;
    srv.response = "HTTP/1.1 200 OK\r\nContent-Length: " + size + "\r\n\r\n";
    auto res = request_with_deadline(srv, "HEAD", "/");
    INFO(size);
    REQUIRE(res.finished);
    CHECK(res.got_response);
    CHECK(res.body.empty());
  }
}

TEST_CASE("http_client_chunked_framing_errors", "http_client_chunked_framing_errors")
{
  for(std::string body :
      {"3\r\nabcXX0\r\n\r\n", "3\r\nabc0\r\n\r\n", "3\r\nabc\nX0\r\n\r\n",
       "3\r\nabc\r\n0\r\n", "3\r\nabc\r\n0\r\nX-Test: cut", "3\r\nabc\r\n0\r\nX-Test: y\r\n",
       "3\r\nabc\r\n0", "3\r\nabc", "3\r\nabc\r\n", "-3\r\nabc\r\n0\r\n\r\n",
       "+3\r\nabc\r\n0\r\n\r\n", "0x3\r\nabc\r\n0\r\n\r\n", "\r\n", "3x\r\nabc\r\n0\r\n\r\n"})
  {
    for(bool split : {false, true})
    {
      framing_server srv;
      srv.byte_by_byte = split;
      srv.response = "HTTP/1.1 200 OK\r\nTransfer-Encoding: chunked\r\n\r\n" + body;
      auto res = request_with_deadline(srv, "GET", "/");
      INFO(body << (split ? " (byte by byte)" : "") << ": " << res.body);
      REQUIRE(res.finished);
      CHECK(res.got_error);
      CHECK(!res.got_response);
    }

    framing_server srv;
    srv.response = "HTTP/1.1 200 OK\r\nTransfer-Encoding: chunked\r\n\r\n" + body;
    auto get = get_with_deadline(srv);
    INFO(body);
    REQUIRE(get.finished);
    CHECK(get.got_error);
    CHECK(!get.got_response);
  }
}

TEST_CASE("http_client_chunked_split_anywhere", "http_client_chunked_split_anywhere")
{
  const std::string body
      = "3;name=value\r\nabc\r\n"
        "A \t; x=\"y\"\r\n0123456789\r\n"
        "1\r\n\r\r\n"
        "0\r\n"
        "X-Trailer: yes\r\n"
        "X-Other: also\r\n"
        "\r\n";
  for(bool hold_open : {false, true})
  {
    framing_server srv;
    srv.byte_by_byte = true;
    srv.hold_open = hold_open;
    srv.response = "HTTP/1.1 200 OK\r\nTransfer-Encoding: chunked\r\n\r\n" + body;
    auto res = request_with_deadline(srv, "GET", "/");
    REQUIRE(res.finished);
    REQUIRE(res.got_response);
    CHECK(res.body == "abc0123456789\r");
  }

  framing_server srv;
  srv.byte_by_byte = true;
  srv.response = "HTTP/1.1 200 OK\r\nTransfer-Encoding: chunked\r\n\r\n" + body;
  auto get = get_with_deadline(srv);
  REQUIRE(get.got_response);
  CHECK(get.body == "abc0123456789\r");
}

TEST_CASE("http_client_transfer_coding_is_the_last_token", "http_client_transfer_coding_is_the_last_token")
{
  SECTION("chunked last")
  {
    for(std::string te : {"chunked", "Chunked", "gzip, chunked", "gzip,chunked", "gzip ,  CHUNKED "})
    {
      framing_server srv;
      srv.response = "HTTP/1.1 200 OK\r\nTransfer-Encoding: " + te
                     + "\r\n\r\n3\r\nabc\r\n0\r\n\r\n";
      auto res = request_with_deadline(srv, "GET", "/");
      INFO(te);
      REQUIRE(res.got_response);
      CHECK(res.body == "abc");
    }
  }
  SECTION("chunked not last: the body ends with the connection")
  {
    for(std::string te : {"notchunked", "chunked, gzip", "x-chunked"})
    {
      framing_server srv;
      srv.response = "HTTP/1.1 200 OK\r\nTransfer-Encoding: " + te + "\r\n\r\nraw body";
      auto res = request_with_deadline(srv, "GET", "/");
      INFO(te);
      REQUIRE(res.got_response);
      CHECK(res.body == "raw body");
    }
  }
}

struct string_error
{
  client_result* result;
  std::atomic_bool* finished;
  void operator()(auto& req, const std::string& msg)
  {
    result->error = msg;
    result->got_error = true;
    *finished = true;
  }
};

TEST_CASE("http_client_error_callback_takes_a_string", "http_client_error_callback_takes_a_string")
{
  framing_server srv;
  srv.response = "HTTP/1.1 200 OK\r\nTransfer-Encoding: chunked\r\n\r\nzz\r\n";
  client_result res;
  std::atomic_bool finished{false};
  asio::io_context ctx;
  using request = ossia::net::http_client_request<test_answer, string_error>;
  auto req = std::make_shared<request>(
      test_answer{&res, &finished}, string_error{&res, &finished}, ctx, "GET",
      "127.0.0.1", "/");
  srv.start();
  req->resolve("127.0.0.1", std::to_string(srv.port));
  const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(10);
  while(!finished && std::chrono::steady_clock::now() < deadline)
    ctx.run_one_for(std::chrono::milliseconds(50));
  req->close();
  srv.join();
  REQUIRE(res.got_error);
  CHECK(res.error == "invalid HTTP chunk size");
}
