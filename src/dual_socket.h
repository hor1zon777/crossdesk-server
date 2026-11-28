/*
 * websocketpp asio 传输层的 socket 策略：运行时决定连接走 TLS 还是明文。
 *
 * 端点设置了 tls_init_handler 时与官方 tls_socket 行为一致；未设置时退化为
 * 明文 TCP（与 basic_socket 一致），供前置 HTTPS 反向代理的部署使用。
 * 这样同一个 server 类型即可覆盖两种模式，无需把 SignalServer 模板化。
 */

#ifndef CROSSDESK_DUAL_SOCKET_H
#define CROSSDESK_DUAL_SOCKET_H

#include <memory>
#include <sstream>
#include <string>
#include <utility>
#include <websocketpp/common/asio.hpp>
#include <websocketpp/common/asio_ssl.hpp>
#include <websocketpp/common/connection_hdl.hpp>
#include <websocketpp/common/functional.hpp>
#include <websocketpp/common/memory.hpp>
#include <websocketpp/transport/asio/security/base.hpp>
#include <websocketpp/uri.hpp>

namespace dual_socket {

namespace wsasio = websocketpp::transport::asio;
namespace lib = websocketpp::lib;

// 同时满足 AsyncReadStream / AsyncWriteStream：按构造方式转发到 TLS 流或裸 TCP。
class stream {
 public:
  using tcp_socket = lib::asio::ip::tcp::socket;
  using tls_stream = lib::asio::ssl::stream<tcp_socket>;
  using executor_type = tcp_socket::executor_type;
  using next_layer_type = tcp_socket;
  using lowest_layer_type = tcp_socket::lowest_layer_type;

  explicit stream(lib::asio::io_service& io) : plain_(new tcp_socket(io)) {}
  stream(lib::asio::io_service& io, lib::asio::ssl::context& ctx)
      : tls_(new tls_stream(io, ctx)) {}

  bool is_tls() const { return tls_ != nullptr; }
  tls_stream& tls() { return *tls_; }
  executor_type get_executor() noexcept { return next_layer().get_executor(); }
  next_layer_type& next_layer() { return tls_ ? tls_->next_layer() : *plain_; }
  const next_layer_type& next_layer() const {
    return tls_ ? tls_->next_layer() : *plain_;
  }
  lowest_layer_type& lowest_layer() { return next_layer().lowest_layer(); }

  template <typename MutableBuffers, typename Handler>
  void async_read_some(const MutableBuffers& buffers, Handler&& handler) {
    if (tls_)
      tls_->async_read_some(buffers, std::forward<Handler>(handler));
    else
      plain_->async_read_some(buffers, std::forward<Handler>(handler));
  }

  template <typename ConstBuffers, typename Handler>
  void async_write_some(const ConstBuffers& buffers, Handler&& handler) {
    if (tls_)
      tls_->async_write_some(buffers, std::forward<Handler>(handler));
    else
      plain_->async_write_some(buffers, std::forward<Handler>(handler));
  }

 private:
  std::unique_ptr<tls_stream> tls_;
  std::unique_ptr<tcp_socket> plain_;
};

typedef lib::function<lib::shared_ptr<lib::asio::ssl::context>(
    websocketpp::connection_hdl)>
    tls_init_handler;

class connection : public lib::enable_shared_from_this<connection> {
 public:
  typedef connection type;
  typedef lib::shared_ptr<type> ptr;
  typedef stream socket_type;
  typedef lib::shared_ptr<socket_type> socket_ptr;
  typedef lib::asio::io_service* io_service_ptr;
  typedef lib::shared_ptr<lib::asio::io_service::strand> strand_ptr;
  typedef lib::shared_ptr<lib::asio::ssl::context> context_ptr;

  explicit connection() {}

  ptr get_shared() { return shared_from_this(); }

  bool is_secure() const { return m_socket && m_socket->is_tls(); }

  socket_type::lowest_layer_type& get_raw_socket() {
    return m_socket->lowest_layer();
  }
  socket_type::next_layer_type& get_next_layer() {
    return m_socket->next_layer();
  }
  socket_type& get_socket() { return *m_socket; }

  void set_tls_init_handler(tls_init_handler h) { m_tls_init_handler = h; }

  std::string get_remote_endpoint(lib::error_code& ec) const {
    std::stringstream s;
    lib::asio::error_code aec;
    auto ep = m_socket->next_layer().remote_endpoint(aec);
    if (aec) {
      ec = wsasio::error::make_error_code(wsasio::error::pass_through);
      s << "Error getting remote endpoint: " << aec << " (" << aec.message()
        << ")";
      return s.str();
    }
    ec = lib::error_code();
    s << ep;
    return s.str();
  }

 protected:
  lib::error_code init_asio(io_service_ptr service, strand_ptr strand,
                            bool is_server) {
    if (m_tls_init_handler) {
      m_context = m_tls_init_handler(m_hdl);
      if (!m_context)
        return wsasio::socket::make_error_code(
            wsasio::socket::error::invalid_tls_context);
      m_socket.reset(new socket_type(*service, *m_context));
    } else {
      m_socket.reset(new socket_type(*service));
    }
    m_strand = strand;
    m_is_server = is_server;
    return lib::error_code();
  }

  void set_uri(websocketpp::uri_ptr u) { m_uri = u; }

  void pre_init(wsasio::socket::init_handler callback) {
    if (m_socket->is_tls() && !m_is_server) {
      if (SSL_set_tlsext_host_name(m_socket->tls().native_handle(),
                                   m_uri->get_host().c_str()) != 1) {
        callback(wsasio::socket::make_error_code(
            wsasio::socket::error::tls_failed_sni_hostname));
        return;
      }
    }
    callback(lib::error_code());
  }

  void post_init(wsasio::socket::init_handler callback) {
    if (!m_socket->is_tls()) {
      callback(lib::error_code());
      return;
    }
    m_ec = wsasio::socket::make_error_code(
        wsasio::socket::error::tls_handshake_timeout);
    auto handler = lib::bind(&type::handle_init, get_shared(), callback,
                             lib::placeholders::_1);
    const auto kind = m_is_server ? lib::asio::ssl::stream_base::server
                                  : lib::asio::ssl::stream_base::client;
    if (m_strand)
      m_socket->tls().async_handshake(kind, m_strand->wrap(handler));
    else
      m_socket->tls().async_handshake(kind, handler);
  }

  void set_handle(websocketpp::connection_hdl hdl) { m_hdl = hdl; }

  void handle_init(wsasio::socket::init_handler callback,
                   lib::asio::error_code const& ec) {
    m_ec = ec ? wsasio::socket::make_error_code(
                    wsasio::socket::error::tls_handshake_failed)
              : lib::error_code();
    callback(m_ec);
  }

  lib::error_code get_ec() const { return m_ec; }

  lib::asio::error_code cancel_socket() {
    lib::asio::error_code ec;
    get_raw_socket().cancel(ec);
    return ec;
  }

  void async_shutdown(wsasio::socket::shutdown_handler callback) {
    if (!m_socket->is_tls()) {
      lib::asio::error_code ec;
      m_socket->next_layer().shutdown(
          lib::asio::ip::tcp::socket::shutdown_both, ec);
      callback(ec);
      return;
    }
    if (m_strand)
      m_socket->tls().async_shutdown(m_strand->wrap(callback));
    else
      m_socket->tls().async_shutdown(callback);
  }

 public:
  template <typename ErrorCodeType>
  static lib::error_code translate_ec(ErrorCodeType ec) {
    if (ec.category() == lib::asio::error::get_ssl_category())
      return websocketpp::transport::error::make_error_code(
          websocketpp::transport::error::tls_error);
    return websocketpp::transport::error::make_error_code(
        websocketpp::transport::error::pass_through);
  }

  static lib::error_code translate_ec(lib::error_code ec) { return ec; }

 private:
  strand_ptr m_strand;
  context_ptr m_context;
  socket_ptr m_socket;
  websocketpp::uri_ptr m_uri;
  bool m_is_server = true;
  lib::error_code m_ec;
  websocketpp::connection_hdl m_hdl;
  tls_init_handler m_tls_init_handler;
};

class endpoint {
 public:
  typedef endpoint type;
  typedef connection socket_con_type;
  typedef socket_con_type::ptr socket_con_ptr;

  explicit endpoint() {}

  bool is_secure() const { return static_cast<bool>(m_tls_init_handler); }

  // 不设置（或设置为空）则所有新连接使用明文 TCP。
  void set_tls_init_handler(tls_init_handler h) { m_tls_init_handler = h; }

 protected:
  lib::error_code init(socket_con_ptr scon) {
    scon->set_tls_init_handler(m_tls_init_handler);
    return lib::error_code();
  }

 private:
  tls_init_handler m_tls_init_handler;
};

}  // namespace dual_socket

#endif
