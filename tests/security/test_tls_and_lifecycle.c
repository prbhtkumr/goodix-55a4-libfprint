// F7: TLS socket deadlines, init/deinit error safety, protocol zero-length
// guard, and truncated stored-print deserialization.
//
// Deterministic regression harness for the fixes added after the independent
// audit review:
//   * goodix_tls_server_init() configures SO_RCVTIMEO/SO_SNDTIMEO on both
//     AF_UNIX sockets and marks thread_started=TRUE; deinit handles partial
//     init (thread_started=FALSE, NULL SSL/ctx) safely.
//   * goodix_tls_server_receive() fails cleanly on an incomplete TLS record
//     within the socket timeout rather than wedging the main thread forever.
//   * goodix_decode_protocol() rejects protocol->length == 0 without wrapping.
//   * fp_print_deserialize() returns NULL + GError on <= 3-byte inputs
//     instead of aborting on g_assert(length > 3).

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/time.h>

#include <glib.h>

#include "drivers/goodixtls/goodixtls.c"
#include "drivers/goodixtls/goodix_proto.h"
#include "fp-print.h"

static int failures = 0;

#define CHECK(cond, msg)                                                     \
  do {                                                                       \
    if (!(cond)) {                                                           \
      fprintf(stderr, "FAIL: %s\n", msg);                                    \
      failures++;                                                            \
    }                                                                        \
  } while (0)

static void dummy_conn_cb(GoodixTlsServer *server, GError *err,
                          gpointer user_data) {
  (void)server;
  (void)user_data;
  g_clear_error(&err);
}

int main(void) {
  // 1. Partial-init deinit safety: thread_started == FALSE, NULL SSL/ctx.
  GoodixTlsServer partial;
  memset(&partial, 0, sizeof(partial));
  partial.sock_fd = -1;
  partial.client_fd = -1;
  partial.thread_started = FALSE;
  CHECK(goodix_tls_server_deinit(&partial, NULL) == TRUE,
        "deinit of unstarted/empty GoodixTlsServer must succeed safely");

  // 2. Full init configures SO_RCVTIMEO/SO_SNDTIMEO on both sockets and
  //    bounds SSL_read() on an incomplete TLS record.
  GoodixTlsServer srv;
  memset(&srv, 0, sizeof(srv));
  srv.connection_callback = dummy_conn_cb;
  GError *err = NULL;
  CHECK(goodix_tls_server_init(&srv, &err) == TRUE,
        "goodix_tls_server_init must succeed");
  CHECK(err == NULL, "goodix_tls_server_init must not set error on success");
  CHECK(srv.thread_started == TRUE, "init must mark thread_started=TRUE");

  struct timeval tv = {0, 0};
  socklen_t tvlen = sizeof(tv);
  CHECK(getsockopt(srv.sock_fd, SOL_SOCKET, SO_RCVTIMEO, &tv, &tvlen) == 0 &&
            tv.tv_sec == GOODIX_TLS_SOCKET_TIMEOUT_SEC,
        "sock_fd must have SO_RCVTIMEO configured");
  tv.tv_sec = 0;
  tvlen = sizeof(tv);
  CHECK(getsockopt(srv.sock_fd, SOL_SOCKET, SO_SNDTIMEO, &tv, &tvlen) == 0 &&
            tv.tv_sec == GOODIX_TLS_SOCKET_TIMEOUT_SEC,
        "sock_fd must have SO_SNDTIMEO configured");
  tv.tv_sec = 0;
  tvlen = sizeof(tv);
  CHECK(getsockopt(srv.client_fd, SOL_SOCKET, SO_RCVTIMEO, &tv, &tvlen) == 0 &&
            tv.tv_sec == GOODIX_TLS_SOCKET_TIMEOUT_SEC,
        "client_fd must have SO_RCVTIMEO configured");
  tv.tv_sec = 0;
  tvlen = sizeof(tv);
  CHECK(getsockopt(srv.client_fd, SOL_SOCKET, SO_SNDTIMEO, &tv, &tvlen) == 0 &&
            tv.tv_sec == GOODIX_TLS_SOCKET_TIMEOUT_SEC,
        "client_fd must have SO_SNDTIMEO configured");

  // Shorten SO_RCVTIMEO to 200ms for a fast deterministic timeout check on
  // an incomplete TLS record: feed a 5-byte TLS record header with no body,
  // then wait for SSL_accept() via goodix_tls_server_wait_accept() and confirm
  // it fails within the deadline instead of hanging forever.
  struct timeval short_tv = {.tv_sec = 0, .tv_usec = 200000};
  CHECK(setsockopt(srv.sock_fd, SOL_SOCKET, SO_RCVTIMEO, &short_tv,
                   sizeof(short_tv)) == 0,
        "setsockopt short timeout for test");
  guint8 partial_rec[5] = {0x16, 0x03, 0x03, 0x00, 0x40};
  CHECK(goodix_tls_client_send(&srv, partial_rec, sizeof(partial_rec)) == 5,
        "write partial TLS record header to client_fd");
  err = NULL;
  CHECK(goodix_tls_server_wait_accept(&srv, &err) == FALSE,
        "incomplete TLS record must fail SSL_accept within SO_RCVTIMEO");
  CHECK(err != NULL, "failed SSL_accept must return GError");
  g_clear_error(&err);

  // Tear down and verify receive on NULL fails.
  CHECK(goodix_tls_server_deinit(&srv, NULL) == TRUE,
        "goodix_tls_server_deinit must succeed cleanly");
  CHECK(srv.thread_started == FALSE, "deinit must clear thread_started");
  CHECK(srv.ssl_layer == NULL && srv.ssl_ctx == NULL,
        "deinit must clear ssl_layer and ssl_ctx");

  guint8 out[16];
  err = NULL;
  CHECK(goodix_tls_server_receive(&srv, out, sizeof(out), &err) < 0,
        "receive on deinitialized server must fail");
  CHECK(err != NULL, "receive on deinitialized server must set GError");
  g_clear_error(&err);

  // 2b. Live SSL_read() deadline check: bind a fresh SSL object to a live
  //     socketpair with a 200ms SO_RCVTIMEO, send an incomplete TLS record,
  //     and verify goodix_tls_server_receive() fails promptly with a GError.
  GoodixTlsServer live_rx;
  memset(&live_rx, 0, sizeof(live_rx));
  live_rx.sock_fd = -1;
  live_rx.client_fd = -1;
  live_rx.ssl_ctx = tls_server_create_ctx();
  CHECK(live_rx.ssl_ctx != NULL, "live_rx SSL_CTX_new");
  tls_server_config_ctx(live_rx.ssl_ctx);
  int live_socks[2] = {-1, -1};
  CHECK(socketpair(AF_UNIX, SOCK_STREAM, 0, live_socks) == 0,
        "live_rx socketpair");
  live_rx.sock_fd = live_socks[0];
  live_rx.client_fd = live_socks[1];
  CHECK(setsockopt(live_rx.sock_fd, SOL_SOCKET, SO_RCVTIMEO, &short_tv,
                   sizeof(short_tv)) == 0,
        "live_rx SO_RCVTIMEO");
  live_rx.ssl_layer = SSL_new(live_rx.ssl_ctx);
  tls_config_ssl(live_rx.ssl_layer);
  CHECK(SSL_set_fd(live_rx.ssl_layer, live_rx.sock_fd) == 1,
        "live_rx SSL_set_fd");
  SSL_set_accept_state(live_rx.ssl_layer);
  CHECK(goodix_tls_client_send(&live_rx, partial_rec, sizeof(partial_rec)) == 5,
        "live_rx write partial TLS record");
  err = NULL;
  CHECK(goodix_tls_server_receive(&live_rx, out, sizeof(out), &err) <= 0,
        "live goodix_tls_server_receive must fail on incomplete record");
  CHECK(err != NULL, "live goodix_tls_server_receive timeout must set GError");
  g_clear_error(&err);
  CHECK(goodix_tls_server_deinit(&live_rx, NULL) == TRUE,
        "live_rx deinit must succeed");

  // 3. goodix_decode_protocol() must reject protocol->length == 0 even when
  //    given a large input buffer.
  guint8 *zero_len_buf = g_malloc0(70000);
  zero_len_buf[0] = 0x20; // cmd
  zero_len_buf[1] = 0x00; // length LE low = 0
  zero_len_buf[2] = 0x00; // length LE high = 0
  guint8 cmd = 0;
  guint8 *payload = NULL;
  guint16 payload_len = 0;
  gboolean valid_cs = FALSE, valid_null_cs = FALSE;
  CHECK(goodix_decode_protocol(zero_len_buf, 70000, &cmd, &payload,
                               &payload_len, &valid_cs, &valid_null_cs) == FALSE,
        "goodix_decode_protocol must reject protocol->length == 0");
  g_free(payload);
  g_free(zero_len_buf);

  // 4. fp_print_deserialize() must reject <= 3-byte inputs and malformed
  //    nested GVariant types cleanly without aborting.
  const guchar short_print[3] = {'F', 'P', '3'};
  for (gsize n = 0; n <= 3; n++) {
    err = NULL;
    FpPrint *p = fp_print_deserialize(short_print, n, &err);
    CHECK(p == NULL, "fp_print_deserialize must return NULL for <= 3 bytes");
    CHECK(err != NULL, "fp_print_deserialize must set GError for <= 3 bytes");
    g_clear_error(&err);
  }
  err = NULL;
  CHECK(fp_print_deserialize(NULL, 10, &err) == NULL && err != NULL,
        "fp_print_deserialize must reject NULL data with GError");
  g_clear_error(&err);

  // Build an FP3 blob claiming FPI_PRINT_SIGFM (type=3) whose nested variant
  // is an int32 instead of "(a(ay))"; must fail cleanly instead of aborting.
  GVariantBuilder bad_dict;
  g_variant_builder_init(&bad_dict, G_VARIANT_TYPE_VARDICT);
  GVariant *bad_v = g_variant_new("(issbymsmsi@a{sv}v)",
                                  3, "goodixtls55x4", "0", FALSE, (guchar)1,
                                  NULL, NULL, G_MININT32,
                                  g_variant_builder_end(&bad_dict),
                                  g_variant_new_int32(42));
  gsize bad_vlen = g_variant_get_size(bad_v);
  guchar *bad_blob = g_malloc(3 + bad_vlen);
  memcpy(bad_blob, "FP3", 3);
  memcpy(bad_blob + 3, g_variant_get_data(bad_v), bad_vlen);
  g_variant_unref(bad_v);
  err = NULL;
  CHECK(fp_print_deserialize(bad_blob, 3 + bad_vlen, &err) == NULL &&
            err != NULL,
        "fp_print_deserialize must reject malformed nested SIGFM GVariant");
  g_clear_error(&err);
  g_free(bad_blob);

  if (failures) {
    fprintf(stderr, "F7: %d check(s) failed\n", failures);
    return 1;
  }
  printf("F7: all checks passed\n");
  return 0;
}
