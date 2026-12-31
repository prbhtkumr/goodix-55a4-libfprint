// F8. Drive real activation and handshake SSMs with a deferred USB backend.
// The runner imposes a wall-clock deadline even if the main context wedges.
#include <openssl/ssl.h>
#include "drivers_api.h"
#include "drivers/goodixtls/goodixtls.h"

static GCancellable *action;
static FpiUsbTransfer *out, *in;
static int completed, resets;
static GError *result_error;

static void submit(FpiUsbTransfer *transfer, guint timeout_ms,
                   GCancellable *cancel, FpiUsbTransferCallback callback,
                   gpointer data) {
  FpiUsbTransfer **slot = transfer->endpoint & 0x80 ? &in : &out;
  g_assert_null(*slot);
  g_assert_nonnull(cancel);
  if (!(transfer->endpoint & 0x80)) {
    g_assert_cmpint(transfer->length, ==, 64);
    g_assert_cmpuint(timeout_ms, ==, 1000);
    g_assert_true(transfer->short_is_error);
  }
  *slot = transfer;
  transfer->callback = callback;
  transfer->user_data = data;
}

static void finish(FpiUsbTransfer *transfer, GError *error) {
  FpiUsbTransferCallback callback = transfer->callback;
  transfer->callback = NULL;
  if (error || !(transfer->endpoint & 0x80))
    transfer->actual_length = error ? -1 : transfer->length;
  callback(transfer, transfer->device, transfer->user_data, error);
  fpi_usb_transfer_unref(transfer);
}

static void deliver(GError *error) {
  finish(g_steal_pointer(&out), error);
}

static void record_done(FpDevice *dev, gpointer data, GError *error) {
  g_assert_cmpint(completed++, ==, 0);
  result_error = error;
}

static int server_flight(GoodixTlsServer *server, guint8 *buf, guint16 size) {
  memset(buf, 0xab, 83);
  return 83;
}

static int client_flights;
static int client_send(GoodixTlsServer *server, guint8 *data, guint16 size) {
  g_assert_cmpuint(size, ==, 2);
  g_assert_cmpuint(data[0], ==, 0xcd);
  client_flights++;
  return size;
}

// Avoid registering the private state enum twice (static and shared libfprint).
#define g_object_get(dev, prop, state, end) (*(state) = FPI_IMAGE_DEVICE_STATE_ACTIVATING)
#define fpi_usb_transfer_submit submit
#define fpi_device_get_cancellable(dev) action
#define goodix_tls_client_send client_send
#define goodix_tls_client_recv server_flight
#include "drivers/goodixtls/goodix.c"
#define fpi_image_device_activate_complete(dev, err) record_done(FP_DEVICE(dev), NULL, err)
#define fpi_device_get_usb_device(dev) NULL
#define g_usb_device_reset(usb, err) (++resets, TRUE)
#define fpi_device_action_is_cancelled(dev) TRUE
#define fpi_image_device_deactivate_complete(dev, err) g_assert_no_error(err)
#undef g_object_get
#undef FP_COMPONENT
#include "drivers/goodixtls/goodix55x4.c"

static FpiDeviceGoodixTlsPrivate *priv;

static FpDevice *fixture(void) {
  FpDevice *dev = g_object_new(fpi_device_goodixtls55x4_get_type(), NULL);
  priv = fpi_device_goodixtls_get_instance_private(FPI_DEVICE_GOODIXTLS(dev));
  goodix_session_init(dev);
  action = g_cancellable_new();
  completed = resets = 0;
  return dev;
}

static void cleanup(FpDevice *dev) {
  g_assert_null(out);
  g_assert_null(in);
  g_assert_null(priv->early_in);
  g_assert_null(priv->write);
  g_assert_cmpint(completed, ==, 1);
  g_clear_error(&result_error);
  goodix_session_deinit(dev, NULL);
  g_clear_object(&action);
  g_object_unref(dev);
}

static gboolean vanish(gpointer data) {
  g_assert_cmpint(g_main_depth(), ==, 1);
  g_assert_nonnull(out);
  g_assert_true(priv->write->cancel == action);
  g_cancellable_cancel(action);
  g_assert_cmpint(completed, ==, 0);
  return G_SOURCE_REMOVE;
}

static void cancel_in_flight(void) {
  g_idle_add(vanish, NULL);
  while (!g_cancellable_is_cancelled(action))
    g_main_context_iteration(NULL, TRUE);
  // A successful kernel completion racing cancellation must still stop.
  deliver(NULL);
  g_assert_error(result_error, G_IO_ERROR, G_IO_ERROR_CANCELLED);
}

static GError *failure(int code) {
  return g_error_new_literal(G_IO_ERROR, code, "injected USB failure");
}

enum { SUCCESS, FAILURE, TIMEOUT, VANISH, CLOSE, DISCONNECT };

static void activation(int mode) {
  FpDevice *dev = fixture();
  dev_activate(FP_IMAGE_DEVICE(dev));
  g_assert_cmpint(completed, ==, 0);
  g_assert_cmpint(priv->write->cmd, ==, GOODIX_CMD_NOP);
  g_assert_false(priv->read_pending);
  if (mode == SUCCESS)
    g_test_expect_message("libfprint", G_LOG_LEVEL_WARNING, "*Receive data error*");
  g_test_expect_message("libfprint", G_LOG_LEVEL_CRITICAL, "*failed during activation*");
  if (mode == VANISH) {
    cancel_in_flight();
  } else if (mode == DISCONNECT) {
    deliver(g_error_new_literal(G_USB_DEVICE_ERROR, G_USB_DEVICE_ERROR_NO_DEVICE,
                                "Reader disconnected"));
    g_assert_error(result_error, G_USB_DEVICE_ERROR, G_USB_DEVICE_ERROR_NO_DEVICE);
  } else if (mode == CLOSE) {
    goodix_session_deinit(dev, NULL);
    g_assert_error(result_error, G_IO_ERROR, G_IO_ERROR_CANCELLED);
    goodix_session_init(dev);
    goodix_start_read_loop(dev);
    deliver(failure(G_IO_ERROR_CANCELLED));
  } else if (mode == SUCCESS) {
    deliver(NULL);
    g_assert_cmpint(priv->write->cmd, ==, GOODIX_CMD_ENABLE_CHIP);
    g_assert_false(priv->read_pending);
    g_assert_null(priv->timeout);
    deliver(NULL);
    g_assert_true(priv->read_pending);
    g_assert_nonnull(priv->timeout);
    finish(g_steal_pointer(&in), failure(G_IO_ERROR_CANCELLED));
    g_assert_error(result_error, G_IO_ERROR, G_IO_ERROR_CANCELLED);
  } else {
    int code = mode == TIMEOUT ? G_IO_ERROR_TIMED_OUT : G_IO_ERROR_FAILED;
    deliver(failure(code));
    while (!out)
      g_main_context_iteration(NULL, TRUE);
    g_assert_cmpint(resets, ==, 1);
    g_assert_cmpint(priv->write->cmd, ==, GOODIX_CMD_NOP);
    deliver(failure(code));
    g_assert_error(result_error, G_IO_ERROR, code);
  }
  g_test_assert_expected_messages();
  if (mode != FAILURE && mode != TIMEOUT)
    g_assert_cmpint(resets, ==, 0);
  cleanup(dev);
}

static void tls_state(FpiSsm *ssm, FpDevice *dev) {
  // Skip only the hardware client flights between the two server writes.
  if (fpi_ssm_get_cur_state(ssm) == TLS_HANDSHAKE_STAGE_KH_EXCHANGE)
    fpi_ssm_jump_to_state(ssm, TLS_HANDSHAKE_STAGE_CHANGE_CIPHER_S);
  else
    tls_handshake_run(ssm, dev);
}

static void ssm_done(FpiSsm *ssm, FpDevice *dev, GError *error) {
  record_done(dev, NULL, error);
}

static void handshake(int mode) {
  FpDevice *dev = fixture();
  goodix_start_read_loop(dev);
  fpi_ssm_start(fpi_ssm_new(dev, tls_state, TLS_HANDSHAKE_STAGE_NUM), ssm_done);
  g_assert_cmpuint(out->buffer[0], ==, GOODIX_FLAGS_TLS);
  deliver(NULL);
  g_assert_cmpint(completed, ==, 0);
  g_assert_cmpuint(out->buffer[0], ==, 0xab);
  g_assert_cmpuint(out->buffer[63], ==, 0);
  if (mode == SUCCESS) {
    deliver(NULL);
    g_assert_cmpint(completed, ==, 0);
    deliver(NULL);
    g_assert_cmpint(completed, ==, 0);
    deliver(NULL);
    g_assert_no_error(result_error);
  } else if (mode == VANISH) {
    cancel_in_flight();
  } else if (mode == CLOSE) {
    FpiUsbTransfer *late = g_steal_pointer(&out);
    goodix_session_deinit(dev, NULL);
    g_assert_error(result_error, G_IO_ERROR, G_IO_ERROR_CANCELLED);
    goodix_session_init(dev);
    goodix_start_read_loop(dev);
    g_clear_object(&action);
    action = g_cancellable_new();
    goodix_send_nop(dev, NULL, NULL);
    GoodixWrite *next = priv->write;
    finish(late, failure(G_IO_ERROR_CANCELLED));
    g_assert_true(priv->write == next);
    deliver(NULL);
  } else {
    int code = mode == TIMEOUT ? G_IO_ERROR_TIMED_OUT : G_IO_ERROR_FAILED;
    deliver(failure(code));
    g_assert_error(result_error, G_IO_ERROR, code);
  }
  cleanup(dev);
}

static void receive_pack(guint8 flags, guint8 *payload, guint16 len) {
  g_autofree guint8 *pack = NULL;
  guint32 size;
  goodix_encode_pack(flags, payload, len, FALSE, &pack, &size);
  g_assert_nonnull(in);
  g_assert_cmpuint(size, <=, in->length);
  memcpy(in->buffer, pack, size);
  in->actual_length = size;
  finish(g_steal_pointer(&in), NULL);
}

static void response(guint8 cmd, gboolean ack) {
  guint8 payload[] = {ack ? cmd : 1, 1};
  g_autofree guint8 *msg = NULL;
  guint32 len;
  goodix_encode_protocol(ack ? GOODIX_CMD_ACK : cmd, payload, sizeof(payload),
                         TRUE, FALSE, &msg, &len);
  receive_pack(GOODIX_FLAGS_MSG_PROTOCOL, msg, len);
}

enum { EARLY, NORMAL, STALE_ACK, STALE_REPLY, STALE_TLS, FAIL_OUT,
       CANCEL_OUT, EARLY_FAIL, EARLY_CANCEL };

static void sleep_after_timeout(int mode) {
  FpDevice *dev = fixture();
  goodix_start_read_loop(dev);
  FPI_DEVICE_GOODIXTLS55X4(dev)->led_state = GOODIX55X4_LED_ON;
  fpi_ssm_start(fpi_ssm_new(dev, sleep_run_state, SLEEP_STAGE_NUM), ssm_done);
  g_assert_cmpuint(priv->write->cmd, ==, 0xae);
  deliver(NULL);
  g_assert_nonnull(in);
  g_test_expect_message("libfprint", G_LOG_LEVEL_WARNING, "*LED command failed*0xae*");
  goodix_receive_timeout_cb(dev, NULL);
  g_test_assert_expected_messages();
  g_assert_cmpuint(priv->write->cmd, ==, 0x60);
  g_assert_nonnull(in);
  g_assert_nonnull(out);

  if (mode == EARLY || mode == EARLY_FAIL || mode == EARLY_CANCEL)
    response(0x60, TRUE);
  if (mode == STALE_ACK || mode == STALE_REPLY) {
    response(0xae, mode == STALE_ACK);
    g_test_expect_message("libfprint", G_LOG_LEVEL_WARNING, "*Invalid *command: 0xae*");
  }
  if (mode == STALE_TLS) {
    guint8 data[] = {0xcd, 0};
    receive_pack(GOODIX_FLAGS_TLS, data, sizeof(data));
  }
  g_assert_cmpint(completed, ==, 0);
  g_assert_cmpuint(priv->write->cmd, ==, 0x60);
  g_assert_null(priv->timeout);
  if (mode >= FAIL_OUT) {
    gboolean cancel = mode == CANCEL_OUT || mode == EARLY_CANCEL;
    if (cancel)
      goodix_cancel_pending(dev, failure(G_IO_ERROR_CANCELLED));
    deliver(failure(G_IO_ERROR_FAILED));
    g_assert_error(result_error, G_IO_ERROR,
                   (cancel ? G_IO_ERROR_CANCELLED : G_IO_ERROR_FAILED));
    if (in) {
      goodix_cancel_receive(dev);
      finish(g_steal_pointer(&in), failure(G_IO_ERROR_CANCELLED));
    }
  } else {
    deliver(NULL);
    g_test_assert_expected_messages();
    if (mode != EARLY) {
      g_assert_null(out);
      g_assert_true(priv->ack);
      response(0x60, TRUE);
    }
    g_assert_nonnull(priv->write);
    g_assert_cmpuint(priv->write->cmd, ==, 0x92);
    deliver(NULL);
    response(0x92, TRUE);
    response(0x92, FALSE);
    g_assert_no_error(result_error);
  }
  cleanup(dev);
}

static void reply_done(FpDevice *dev, guint8 *data, guint16 len,
                       gpointer user_data, GError *error) {
  g_assert_no_error(error);
  g_assert_cmpuint(len, ==, 2);
  g_assert_cmpuint(data[0], ==, 1);
  record_done(dev, NULL, NULL);
}

static void early_reply(void) {
  FpDevice *dev = fixture();
  guint8 payload[] = {1, 0, 0x32};
  goodix_start_read_loop(dev);
  goodix_receive_data(dev);
  goodix_send_protocol(dev, GOODIX_CMD_QUERY_MCU_STATE, payload, sizeof(payload),
                       NULL, TRUE, GOODIX_TIMEOUT, TRUE, reply_done, NULL);
  response(0xae, FALSE);
  g_assert_cmpint(completed, ==, 0);
  g_test_expect_message("libfprint", G_LOG_LEVEL_WARNING, "*Didn't get ACK*0xae*");
  deliver(NULL);
  g_test_assert_expected_messages();
  cleanup(dev);
}

static void early_tls(void) {
  FpDevice *dev = fixture();
  guint8 data[] = {0xcd, 0};
  goodix_start_read_loop(dev);
  goodix_receive_data(dev);
  fpi_ssm_start(fpi_ssm_new(dev, tls_handshake_run, TLS_HANDSHAKE_STAGE_NUM), ssm_done);
  deliver(NULL);
  receive_pack(GOODIX_FLAGS_TLS, data, sizeof(data));
  g_assert_cmpint(client_flights, ==, 0);
  deliver(NULL);
  g_assert_cmpint(client_flights, ==, 1);
  receive_pack(GOODIX_FLAGS_TLS, data, sizeof(data));
  receive_pack(GOODIX_FLAGS_TLS, data, sizeof(data));
  g_assert_cmpint(client_flights, ==, 3);
  deliver(NULL);
  deliver(NULL);
  g_assert_no_error(result_error);
  cleanup(dev);
}

int main(void) {
  for (int mode = SUCCESS; mode <= CLOSE; ++mode) {
    activation(mode);
    handshake(mode);
  }
  activation(DISCONNECT);
  for (int mode = EARLY; mode <= EARLY_CANCEL; ++mode)
    sleep_after_timeout(mode);
  early_reply();
  early_tls();
  g_print("F8: 22 activation, sleep, reply and TLS cases passed\n");
  return 0;
}
