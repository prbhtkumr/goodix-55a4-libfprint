// F6: disconnect-teardown receive state.
//
// Regression test: disconnect teardown race. Completions arriving after
// dev_deinit must be dropped cleanly instead of touching freed reassembly
// buffers. Covers both layers: deinit clears data/length/inited before
// teardown, and the receive callback drops completions when !inited.

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <glib.h>

#include "drivers/goodixtls/goodix.c"     // receive path + deinit contract

// Record shutdown commands without submitting transfers to a real bus.
// Keep goodix.c above intact for the receive/teardown checks below.
static GoodixCmdCallback led_done;
static GoodixNoneCallback sleep_done;
static gpointer led_data, sleep_data;
static gboolean cancelled;
static int releases, completions, deactivations;
static gboolean enrolling;
static int retry_reports, finger_off;
static GSource *last_dev_timeout;

static GSource *record_dev_timeout(FpDevice *dev, guint interval,
                                   FpTimeoutFunc func, gpointer user_data,
                                   GDestroyNotify destroy_notify) {
  last_dev_timeout =
      fpi_device_add_timeout(dev, interval, func, user_data, destroy_notify);
  return last_dev_timeout;
}

static void record_retry(FpImageDevice *dev, FpDeviceRetry reason) {
  g_assert_true(enrolling);
  g_assert_cmpint(reason, ==, FP_DEVICE_RETRY_CENTER_FINGER);
  retry_reports++;
}

static void record_finger(FpImageDevice *dev, gboolean present);

static void record_led(FpDevice *dev, guint8 cmd, guint8 *payload, guint16 len,
                       GDestroyNotify destroy, gboolean checksum, guint timeout,
                       gboolean reply, GoodixCmdCallback callback, gpointer data) {
  g_assert_cmpuint(cmd, ==, GOODIX_CMD_QUERY_MCU_STATE);
  g_assert_cmpuint(timeout, >, 0);
  g_assert_true(reply);
  g_assert_cmpuint(len, ==, 3);
  g_assert_cmpuint(payload[0], ==, 1);
  led_data = data;
  led_done = callback;
}

static void record_sleep(FpDevice *dev, guint8 delay, GoodixNoneCallback callback,
                         gpointer data) {
  sleep_data = data;
  sleep_done = callback;
}

static void record_deactivate_complete(FpImageDevice *dev, GError *error) {
  (void)dev;
  deactivations++;
  g_clear_error(&error);
}

#define goodix_send_protocol record_led
#define fpi_device_get_current_action(dev) \
  (enrolling ? FPI_DEVICE_ACTION_ENROLL : fpi_device_get_current_action(dev))
#define fpi_image_device_retry_scan record_retry
#define fpi_image_device_report_finger_status record_finger
#define fpi_device_action_is_cancelled(dev) cancelled
#define fpi_device_add_timeout record_dev_timeout
#define goodix_send_mcu_switch_to_sleep_mode record_sleep
#define goodix_session_deinit(dev, error) ((void) 0)
#define fpi_device_get_usb_device(dev) NULL
#define g_usb_device_release_interface(usb, iface, flags, error) (++releases, TRUE)
#define fpi_image_device_close_complete(dev, error) ((void) ++completions)
#define fpi_image_device_deactivate_complete record_deactivate_complete
#include "drivers/goodixtls/goodix55x4.c"
#undef goodix_send_protocol
#undef fpi_device_get_current_action
#undef fpi_image_device_retry_scan
#undef fpi_image_device_report_finger_status
#undef fpi_device_action_is_cancelled
#undef fpi_device_add_timeout
#undef goodix_send_mcu_switch_to_sleep_mode
#undef goodix_session_deinit
#undef fpi_device_get_usb_device
#undef g_usb_device_release_interface
#undef fpi_image_device_close_complete
#undef fpi_image_device_deactivate_complete

static int failures = 0;
static int terminal_cb_calls = 0;
static GQuark terminal_cb_domain = 0;
static gint terminal_cb_code = 0;
static int retry_ssm_calls = 0;
static GQuark retry_ssm_domain = 0;
static gint retry_ssm_code = 0;

static void retry_ssm_state(FpiSsm *ssm, FpDevice *dev) {
  (void)ssm;
  (void)dev;
}

static void retry_ssm_done(FpiSsm *ssm, FpDevice *dev, GError *error) {
  (void)ssm;
  (void)dev;
  retry_ssm_calls++;
  if (error) {
    retry_ssm_domain = error->domain;
    retry_ssm_code = error->code;
    g_error_free(error);
  }
}

static void terminal_err_cb(FpDevice *dev, guint8 *data, guint16 length,
                            gpointer user_data, GError *error) {
  (void)dev;
  (void)data;
  (void)length;
  (void)user_data;
  terminal_cb_calls++;
  if (error) {
    terminal_cb_domain = error->domain;
    terminal_cb_code = error->code;
    g_error_free(error);
  }
}

#define CHECK(cond, msg)                                                     \
  do {                                                                       \
    if (!(cond)) {                                                           \
      fprintf(stderr, "FAIL: %s\n", msg);                                    \
      failures++;                                                            \
    }                                                                        \
  } while (0)

static void record_finger(FpImageDevice *dev, gboolean present) {
  g_assert_false(present);
  g_assert_null(FPI_DEVICE_GOODIXTLS55X4(dev)->active_scan_ssm);
  finger_off++;
}

static void test_enroll_retry(FpiDeviceGoodixTls55X4 *self) {
  FpDevice *dev = FP_DEVICE(self);
  enrolling = TRUE;
  FpiSsm *ssm = fpi_ssm_new(dev, retry_ssm_state, SCAN_STAGE_NUM);
  self->active_scan_ssm = ssm;
  fpi_ssm_start(ssm, scan_complete);
  fpi_ssm_jump_to_state(ssm, SCAN_STAGE_GET_IMG);
  scan_fail_retry(dev, ssm, FP_DEVICE_RETRY_CENTER_FINGER);
  g_assert_true(self->active_scan_ssm == ssm);
  CHECK(retry_reports == 1 && fpi_ssm_get_cur_state(ssm) == SCAN_STAGE_SWITCH_TO_FDT_MODE2,
        "enroll retry must report once and continue to the lift sequence");
  // Simulate completion of the intervening USB commands.
  fpi_ssm_jump_to_state(ssm, SCAN_STAGE_SWITCH_TO_FDT_DONE);
  scan_run_state(ssm, dev);
  CHECK(finger_off == 1, "enroll retry must report lift after clearing the scan");
  enrolling = FALSE;
}

static void test_sleep_led(FpiDeviceGoodixTls55X4 *self) {
  FpDevice *dev = FP_DEVICE(self);
  for (int cancel = 0; cancel <= 1; cancel++) {
    cancelled = cancel;
    led_done = NULL;
    sleep_done = NULL;
    self->led_state = GOODIX55X4_LED_ON;
    self->led_want_on = TRUE;
    FpiSsm *ssm = fpi_ssm_new(dev, sleep_run_state, SLEEP_STAGE_NUM);
    fpi_ssm_start(ssm, retry_ssm_done);
    if (cancel) {
      g_assert_nonnull(led_done);
      g_assert_true(led_data == ssm);
      CHECK(!sleep_done, "cancel must await LED-off before sleep");
      led_done(dev, NULL, 0, led_data, NULL);
      CHECK(self->led_state == GOODIX55X4_LED_OFF, "cancel must switch off LED");
    } else {
      CHECK(!led_done, "normal verify retries must keep LED steady");
    }
    CHECK(sleep_done && sleep_data == ssm, "sleep must follow the LED stage");
    fpi_ssm_mark_completed(ssm);
  }
}

static void test_close(FpiDeviceGoodixTls55X4 *self) {
  FpDevice *dev = FP_DEVICE(self);
  dev_deinit(FP_IMAGE_DEVICE(dev));
  while (!completions)
    g_main_context_iteration(NULL, TRUE);
  CHECK(!led_done && releases == 1 && completions == 1,
        "claim-only close must not start an LED command");

  for (int failure = 0; failure <= 2; failure++) {
    releases = completions = 0;
    led_done = NULL;
    sleep_done = NULL;
    self->led_state = GOODIX55X4_LED_ON;
    self->led_want_on = TRUE;
    dev_deinit(FP_IMAGE_DEVICE(dev));
    g_assert_nonnull(led_done);
    g_assert_null(led_data);
    CHECK(!releases && !completions && !sleep_done, "close must await LED");
    led_done(dev, NULL, 0, NULL, failure == 1 ?
             g_error_new_literal(G_IO_ERROR, G_IO_ERROR_TIMED_OUT, "LED") : NULL);
    if (failure != 1) {
      g_assert_nonnull(sleep_done);
      g_assert_null(sleep_data);
      CHECK(!releases && !completions, "close must await sleep ACK");
      sleep_done(dev, NULL, failure == 2 ?
                 g_error_new_literal(G_IO_ERROR, G_IO_ERROR_TIMED_OUT, "sleep") : NULL);
    } else {
      CHECK(!sleep_done, "failed LED must skip sleep");
    }
    while (!completions)
      g_main_context_iteration(NULL, TRUE);
    CHECK(releases == 1 && completions == 1, "close must release and complete once");
  }
}

static void test_calibration(FpiDeviceGoodixTls55X4 *self) {
  FpDevice *dev = FP_DEVICE(self);
  guint8 frame[GOODIX55X4_RAW_FRAME_SIZE] = {0};
  guint8 probe[GOODIX55X4_FDT_REPLY_HDR + GOODIX55X4_FDT_ZONES * 2] = {0};
  guint8 payload[GOODIX55X4_FDT_PAYLOAD_LEN];
  FpiSsm *ssm = fpi_ssm_new(dev, retry_ssm_state, SCAN_EMPTY_NUM);
  fpi_ssm_start(ssm, retry_ssm_done);
  retry_calibration(dev, ssm);
  CHECK(fpi_ssm_get_cur_state(ssm) == SCAN_EMPTY_FDT_BASELINE,
        "retry must repeat the FDT probe");
  probe[GOODIX55X4_FDT_REPLY_HDR] = 80;
  check_fdt_baseline(dev, probe, sizeof(probe), ssm, NULL);
  CHECK(!self->fdt_thresholds_valid, "unconfirmed thresholds must stay provisional");
  decode_frame(self->cal_prev, frame);
  self->cal_have_prev = TRUE;
  on_scan_empty_img(dev, frame, sizeof(frame), ssm, NULL);
  CHECK(self->fdt_thresholds_valid && self->fdt_thresholds[0] == 40,
        "stable calibration must commit the measured thresholds");

  goodix55X4_reset_state(self);
  probe[GOODIX55X4_FDT_REPLY_HDR] = 100;
  learn_fdt_thresholds(self, probe, sizeof(probe));
  self->cal_attempts = GOODIX55X4_CAL_MAX_ATTEMPTS - 1;
  ssm = fpi_ssm_new(dev, retry_ssm_state, SCAN_EMPTY_NUM);
  fpi_ssm_start(ssm, retry_ssm_done);
  fpi_ssm_jump_to_state(ssm, SCAN_EMPTY_GET_IMG);
  on_scan_empty_img(dev, frame, sizeof(frame), ssm, NULL);
  build_fdt_payload(self, 0x0c, payload);
  CHECK(payload[3] == 40, "retry exhaustion must keep the confirmed thresholds");
  learn_fdt_thresholds(self, probe, 2);
  CHECK(!self->cal_thresholds_valid, "short probe must invalidate the pending measurement");
}

static int drain_cb_calls;
static guint16 drain_cb_last_len;
static void record_drain_cb(FpDevice *dev, guint8 *data, guint16 length,
                            gpointer user_data, GError *error) {
  (void)dev;
  (void)data;
  (void)user_data;
  drain_cb_calls++;
  drain_cb_last_len = length;
  g_clear_error(&error);
}

static void feed_protocol_msg(FpDevice *dev, guint8 cmd, const guint8 *payload,
                              guint16 payload_len) {
  guint8 *proto = NULL;
  guint32 proto_len = 0;
  goodix_encode_protocol(cmd, payload, payload_len, TRUE, FALSE, &proto,
                         &proto_len);
  goodix_receive_protocol(dev, proto, proto_len);
  g_free(proto);
}

static void feed_ack_msg(FpDevice *dev, guint8 acked_cmd) {
  GoodixAck ack = {.cmd = acked_cmd, .always_true = TRUE, .has_no_config = FALSE};
  feed_protocol_msg(dev, GOODIX_CMD_ACK, (const guint8 *)&ack, sizeof(ack));
}

static void test_deactivate_cancel_drain(FpiDeviceGoodixTls55X4 *self) {
  FpDevice *dev = FP_DEVICE(self);
  FpiDeviceGoodixTlsPrivate *priv =
      fpi_device_goodixtls_get_instance_private((FpiDeviceGoodixTls *)self);
  guint8 fdt_payload[28] = {0};

  // 1. Post-ACK 0x36 cancelled by dev_deactivate(): late 0x36 reply drains
  // silently once, while a second unexpected 0x36 still warns.
  FpiSsm *ssm = fpi_ssm_new(dev, retry_ssm_state, SCAN_STAGE_NUM);
  self->active_scan_ssm = ssm;
  fpi_ssm_start(ssm, scan_complete);
  fpi_ssm_jump_to_state(ssm, SCAN_STAGE_SWITCH_TO_FDT_MODE2);
  GoodixCallbackInfo *cb = g_new0(GoodixCallbackInfo, 1);
  cb->callback = G_CALLBACK(check_none_cmd);
  cb->user_data = ssm;
  priv->cmd = GOODIX_CMD_MCU_SWITCH_TO_FDT_MODE;
  priv->ack = FALSE;
  priv->reply = TRUE;
  priv->callback = goodix_receive_default;
  priv->user_data = cb;

  last_dev_timeout = NULL;
  dev_deactivate(FP_IMAGE_DEVICE(dev));
  CHECK(self->active_scan_ssm == NULL, "dev_deactivate must clear active_scan_ssm");
  CHECK(priv->drain_cmd == GOODIX_CMD_MCU_SWITCH_TO_FDT_MODE &&
            !priv->drain_ack && priv->drain_reply,
        "dev_deactivate must arm one-shot reply drain for post-ACK 0x36");
  CHECK(last_dev_timeout != NULL, "dev_deactivate must schedule sleep_start");
  g_clear_pointer(&last_dev_timeout, g_source_destroy);

  feed_protocol_msg(dev, GOODIX_CMD_MCU_SWITCH_TO_FDT_MODE, fdt_payload,
                    sizeof(fdt_payload));
  CHECK(priv->drain_cmd == 0 && !priv->drain_ack && !priv->drain_reply,
        "late 0x36 reply must clear drain state");

  g_test_expect_message("libfprint", G_LOG_LEVEL_WARNING,
                        "*Didn't excpect a reply for command: 0x36");
  feed_protocol_msg(dev, GOODIX_CMD_MCU_SWITCH_TO_FDT_MODE, fdt_payload,
                    sizeof(fdt_payload));
  g_test_assert_expected_messages();

  // 2. Pre-ACK 0x36 cancelled by dev_deactivate() interleaved with 0x60 sleep:
  // cancelled 0x36 ACK + reply drain silently while 0x60 completes cleanly.
  ssm = fpi_ssm_new(dev, retry_ssm_state, SCAN_STAGE_NUM);
  self->active_scan_ssm = ssm;
  fpi_ssm_start(ssm, scan_complete);
  fpi_ssm_jump_to_state(ssm, SCAN_STAGE_SWITCH_TO_FDT_MODE);
  cb = g_new0(GoodixCallbackInfo, 1);
  cb->callback = G_CALLBACK(check_none_cmd);
  cb->user_data = ssm;
  priv->cmd = GOODIX_CMD_MCU_SWITCH_TO_FDT_MODE;
  priv->ack = TRUE;
  priv->reply = TRUE;
  priv->callback = goodix_receive_default;
  priv->user_data = cb;

  dev_deactivate(FP_IMAGE_DEVICE(dev));
  g_clear_pointer(&last_dev_timeout, g_source_destroy);
  CHECK(priv->drain_cmd == GOODIX_CMD_MCU_SWITCH_TO_FDT_MODE &&
            priv->drain_ack && priv->drain_reply,
        "dev_deactivate must arm ACK+reply drain for pre-ACK 0x36");

  // Simulate 0x60 sleep starting before the cancelled 0x36 packets arrive.
  drain_cb_calls = 0;
  priv->cmd = GOODIX_CMD_MCU_SWITCH_TO_SLEEP_MODE;
  priv->ack = TRUE;
  priv->reply = FALSE;
  priv->callback = record_drain_cb;
  priv->user_data = NULL;

  feed_ack_msg(dev, GOODIX_CMD_MCU_SWITCH_TO_FDT_MODE);
  CHECK(!priv->drain_ack && priv->drain_reply && priv->ack &&
            drain_cb_calls == 0,
        "cancelled 0x36 ACK must drain without disturbing 0x60");
  feed_protocol_msg(dev, GOODIX_CMD_MCU_SWITCH_TO_FDT_MODE, fdt_payload,
                    sizeof(fdt_payload));
  CHECK(priv->drain_cmd == 0 && !priv->drain_reply && priv->ack &&
            drain_cb_calls == 0,
        "cancelled 0x36 reply must drain without disturbing 0x60");
  feed_ack_msg(dev, GOODIX_CMD_MCU_SWITCH_TO_SLEEP_MODE);
  CHECK(drain_cb_calls == 1 && !priv->ack,
        "0x60 ACK must still complete sleep cleanly");

  // 3. Pre-ACK 0x34 cancelled by dev_deactivate() drains its late ACK silently.
  ssm = fpi_ssm_new(dev, retry_ssm_state, SCAN_STAGE_NUM);
  self->active_scan_ssm = ssm;
  fpi_ssm_start(ssm, scan_complete);
  fpi_ssm_jump_to_state(ssm, SCAN_STAGE_SWITCH_TO_FDT_UP_NO_REPLY);
  cb = g_new0(GoodixCallbackInfo, 1);
  cb->callback = G_CALLBACK(check_none_cmd);
  cb->user_data = ssm;
  priv->cmd = GOODIX_CMD_MCU_SWITCH_TO_FDT_UP;
  priv->ack = TRUE;
  priv->reply = FALSE;
  priv->callback = goodix_receive_default;
  priv->user_data = cb;

  dev_deactivate(FP_IMAGE_DEVICE(dev));
  g_clear_pointer(&last_dev_timeout, g_source_destroy);
  feed_ack_msg(dev, GOODIX_CMD_MCU_SWITCH_TO_FDT_UP);
  CHECK(priv->drain_cmd == 0 && !priv->drain_ack && !priv->drain_reply,
        "cancelled 0x34 ACK must drain cleanly");

  // 4. Cancelled 0x20 GET_IMAGE drains late TLS_DATA (0xb2) without feeding it
  // into a subsequent 0x60 sleep command, and drains unsolicited 0xd0 silently.
  priv->cmd = GOODIX_CMD_MCU_GET_IMAGE;
  priv->ack = FALSE;
  priv->reply = TRUE;
  priv->callback = record_drain_cb;
  priv->user_data = NULL;
  drain_cb_calls = 0;
  goodix_cancel_pending(dev, g_error_new_literal(G_IO_ERROR,
                                                 G_IO_ERROR_CANCELLED, "cancel"));
  CHECK(drain_cb_calls == 1 && priv->drain_cmd == GOODIX_CMD_MCU_GET_IMAGE &&
            priv->drain_reply,
        "goodix_cancel_pending must arm TLS image drain for 0x20");

  priv->cmd = GOODIX_CMD_MCU_SWITCH_TO_SLEEP_MODE;
  priv->ack = TRUE;
  priv->reply = FALSE;
  priv->callback = record_drain_cb;
  guint8 tls_payload[16] = {0};
  guint8 *pack = NULL;
  guint32 pack_len = 0;
  goodix_encode_pack(GOODIX_FLAGS_TLS_DATA, tls_payload, sizeof(tls_payload),
                     FALSE, &pack, &pack_len);
  goodix_receive_pack(dev, pack, pack_len);
  CHECK(drain_cb_calls == 1 && priv->ack && priv->drain_cmd == 0 &&
            !priv->drain_reply,
        "cancelled 0x20 TLS_DATA must drain without completing 0x60");

  // Replaying a duplicate TLS_DATA after the one-shot drain is consumed must
  // warn and drop without completing 0x60; 0x60's genuine ACK completes it once.
  g_test_expect_message("libfprint", G_LOG_LEVEL_WARNING,
                        "*Unexpected TLS data msg (active cmd: 0x60)");
  goodix_receive_pack(dev, pack, pack_len);
  g_test_assert_expected_messages();
  CHECK(drain_cb_calls == 1 && priv->ack,
        "duplicate unexpected TLS_DATA must not complete 0x60");
  feed_ack_msg(dev, GOODIX_CMD_MCU_SWITCH_TO_SLEEP_MODE);
  CHECK(drain_cb_calls == 2 && !priv->ack,
        "0x60 genuine ACK must still complete sleep exactly once");

  // Normal active 0x20 GET_IMAGE reception must still deliver payload+9.
  priv->cmd = GOODIX_CMD_MCU_GET_IMAGE;
  priv->ack = FALSE;
  priv->reply = TRUE;
  priv->callback = record_drain_cb;
  priv->user_data = NULL;
  drain_cb_calls = 0;
  drain_cb_last_len = 0;
  goodix_receive_pack(dev, pack, pack_len);
  g_free(pack);
  CHECK(drain_cb_calls == 1 && drain_cb_last_len == sizeof(tls_payload) - 9 &&
            !priv->reply,
        "active 0x20 GET_IMAGE must still deliver TLS_DATA payload");

  priv->cmd = GOODIX_CMD_MCU_GET_IMAGE;
  priv->ack = FALSE;
  priv->reply = TRUE;
  priv->callback = NULL;
  goodix_cancel_pending(dev, g_error_new_literal(G_IO_ERROR,
                                                 G_IO_ERROR_CANCELLED, "cancel"));
  feed_protocol_msg(dev, GOODIX_CMD_REQUEST_TLS_CONNECTION, fdt_payload, 2);
  CHECK(priv->drain_cmd == 0 && !priv->drain_reply,
        "cancelled 0x20 unsolicited 0xd0 must drain silently");

  // 5. dev_deactivate() retry_timeout cancellation path remains intact and
  // sleep_complete() error cleanup clears drain state and completes deactivate.
  ssm = fpi_ssm_new(dev, retry_ssm_state, SCAN_STAGE_NUM);
  self->active_scan_ssm = ssm;
  fpi_ssm_start(ssm, scan_complete);
  schedule_retry(dev, 500, retry_finger_poll, ssm);
  CHECK(self->retry_timeout != NULL, "schedule_retry must arm retry_timeout");
  dev_deactivate(FP_IMAGE_DEVICE(dev));
  g_clear_pointer(&last_dev_timeout, g_source_destroy);
  CHECK(self->retry_timeout == NULL && self->retry_ssm == NULL &&
            self->active_scan_ssm == NULL,
        "dev_deactivate must cancel parked retry timer and scan SSM");

  deactivations = 0;
  priv->drain_cmd = GOODIX_CMD_MCU_SWITCH_TO_FDT_MODE;
  priv->drain_reply = TRUE;
  FpiSsm *sleep_ssm = fpi_ssm_new(dev, retry_ssm_state, SLEEP_STAGE_NUM);
  fpi_ssm_start(sleep_ssm, sleep_complete);
  g_test_expect_message("libfprint", G_LOG_LEVEL_CRITICAL,
                        "*failed to sleep: sleep timeout*");
  fpi_ssm_mark_failed(sleep_ssm,
                      g_error_new_literal(G_IO_ERROR, G_IO_ERROR_TIMED_OUT,
                                          "sleep timeout"));
  g_test_assert_expected_messages();
  CHECK(priv->drain_cmd == 0 && !priv->drain_ack && !priv->drain_reply &&
            deactivations == 1,
        "sleep_complete error path must clear drain state and complete deactivate");
}

int main(void) {
  FpiDeviceGoodixTls55X4 *gdev =
      g_object_new(fpi_device_goodixtls55x4_get_type(), "fpi-driver-data",
                   (guint64)GOODIX_55X4_FLAG_LEARN_FDT, NULL);
  FpDevice *dev = FP_DEVICE(gdev);
  FpiDeviceGoodixTlsPrivate *priv =
      fpi_device_goodixtls_get_instance_private((FpiDeviceGoodixTls *)gdev);

  // Mid-session state as the field crash had it: a partial pack buffered
  // (non-NULL data, stale nonzero length), a command waiting for its reply,
  // a read in flight, device marked inited.
  priv->session_gen = 1;
  priv->transfer_cancel_tkn = g_cancellable_new();
  priv->data = g_malloc(64);
  memset(priv->data, 0xa5, 64);
  priv->length = 42;
  priv->inited = TRUE;
  priv->read_pending = TRUE;
  priv->ack = TRUE;

  // The 55x4 tears down the session before the separately tested USB release.
  GError *error = NULL;
  goodix_session_deinit(dev, &error);
  g_assert_no_error(error);

  // Contract: no receive state may survive close, and the old cancellable
  // reference must be dropped.
  CHECK(priv->data == NULL, "deinit must NULL priv->data (dangling buffer)");
  CHECK(priv->length == 0, "deinit must reset priv->length");
  CHECK(priv->inited == FALSE, "deinit must clear priv->inited");
  CHECK(priv->read_pending == FALSE, "deinit must clear priv->read_pending");
  CHECK(priv->transfer_cancel_tkn == NULL,
        "deinit must unref and NULL priv->transfer_cancel_tkn");
  CHECK(priv->session_gen > 1, "deinit must advance priv->session_gen");

  // Straggler completion while closed: must be dropped before receive_pack.
  FpiUsbTransfer *xfer = fpi_usb_transfer_new(dev);
  guint8 *xbuf = g_malloc0(32);
  xfer->buffer = xbuf;
  xfer->length = 32;
  xfer->actual_length = 32;
  goodix_receive_data_cb(xfer, dev, GSIZE_TO_POINTER(1), NULL);

  // The gate must have dropped it: no fresh reassembly buffer may exist.
  CHECK(priv->data == NULL, "straggler completion must be dropped pre-receive_pack");
  CHECK(priv->length == 0, "straggler completion must not accumulate");

  // Close+reopen interleaving: reopen advances session_gen and starts a new
  // read. A straggler from session 1 must NOT clear the new session's
  // read_pending or accumulate into priv->data.
  priv->session_gen++;
  priv->transfer_cancel_tkn = g_cancellable_new();
  priv->inited = TRUE;
  priv->read_pending = TRUE;
  goodix_receive_data_cb(xfer, dev, GSIZE_TO_POINTER(1), NULL);
  CHECK(priv->read_pending == TRUE,
        "stale session completion must not clear new session read_pending");
  CHECK(priv->data == NULL,
        "stale session completion must not touch new session reassembly buffer");
  fpi_usb_transfer_unref(xfer);
  g_free(xbuf);

  // Consequence layer: even direct entry into goodix_receive_pack () after
  // close must be memory-safe - with data NULL it starts a fresh, bounded
  // buffer (ASan watches every allocation here).
  guint8 chunk[32];
  memset(chunk, 0x5a, sizeof(chunk));
  goodix_receive_pack(dev, chunk, sizeof(chunk));
  CHECK(priv->length <= GOODIX_EP_IN_MAX_BUF_SIZE,
        "reassembly stays bounded after late entry");
  g_clear_pointer(&priv->data, g_free);
  priv->length = 0;

  // Terminal USB error handling: a current-session NO_DEVICE or CANCELLED
  // bulk-IN error must complete the pending command exactly once, clear
  // partial reassembly state, and stop resubmitting reads.
  struct {
    GQuark domain;
    gint code;
    const char *label;
  } term_cases[2] = {
      {G_USB_DEVICE_ERROR, G_USB_DEVICE_ERROR_NO_DEVICE, "NO_DEVICE"},
      {G_IO_ERROR, G_IO_ERROR_CANCELLED, "CANCELLED"},
  };
  for (size_t i = 0; i < G_N_ELEMENTS(term_cases); i++) {
    terminal_cb_calls = 0;
    terminal_cb_domain = 0;
    terminal_cb_code = 0;
    priv->data = g_malloc0(16);
    priv->length = 16;
    priv->inited = TRUE;
    priv->read_pending = TRUE;
    priv->ack = TRUE;
    priv->reply = TRUE;
    priv->callback = terminal_err_cb;
    priv->user_data = NULL;

    FpiUsbTransfer *tx = fpi_usb_transfer_new(dev);
    GError *terr = g_error_new_literal(term_cases[i].domain,
                                       term_cases[i].code,
                                       term_cases[i].label);
    goodix_receive_data_cb(tx, dev, GSIZE_TO_POINTER(priv->session_gen), terr);
    fpi_usb_transfer_unref(tx);

    CHECK(terminal_cb_calls == 1,
          "terminal USB error must invoke pending command callback once");
    CHECK(terminal_cb_domain == term_cases[i].domain &&
              terminal_cb_code == term_cases[i].code,
          "terminal USB error must forward original GError domain/code");
    CHECK(priv->data == NULL && priv->length == 0,
          "terminal USB error must clear partial reassembly buffer");
    CHECK(priv->ack == FALSE && priv->reply == FALSE,
          "terminal USB error must clear pending command state");
    CHECK(priv->read_pending == FALSE,
          "terminal USB error must not resubmit bulk-IN read");
  }

  // Retry rejection cleanup: scan_fail_retry() must free buffered frames and
  // reset poll_attempts without invalidating empty_img_valid, and fail a
  // non-enroll SSM with the requested FP_DEVICE_RETRY code.
  gdev->frames = g_slist_append(NULL, g_malloc0(GOODIX55X4_FRAME_SIZE * sizeof(Goodix55X4Pix)));
  gdev->empty_img_valid = TRUE;
  gdev->poll_attempts = 7;
  retry_ssm_calls = 0;
  retry_ssm_domain = 0;
  retry_ssm_code = 0;
  FpiSsm *retry_ssm = fpi_ssm_new(dev, retry_ssm_state, SCAN_STAGE_NUM);
  fpi_ssm_start(retry_ssm, retry_ssm_done);
  scan_fail_retry(dev, retry_ssm, FP_DEVICE_RETRY_CENTER_FINGER);
  CHECK(gdev->frames == NULL,
        "scan_fail_retry must free buffered self->frames");
  CHECK(gdev->empty_img_valid == TRUE,
        "scan_fail_retry must preserve calibration baseline");
  CHECK(gdev->poll_attempts == 0,
        "scan_fail_retry must reset poll_attempts");
  CHECK(retry_ssm_calls == 1 && retry_ssm_domain == FP_DEVICE_RETRY &&
            retry_ssm_code == FP_DEVICE_RETRY_CENTER_FINGER,
        "scan_fail_retry must deliver FP_DEVICE_RETRY_CENTER_FINGER on non-enroll");

  test_enroll_retry(gdev);
  test_calibration(gdev);
  test_close(gdev);
  test_sleep_led(gdev);
  test_deactivate_cancel_drain(gdev);
  g_clear_object(&priv->transfer_cancel_tkn);
  g_object_unref(gdev);

  if (failures) {
    fprintf(stderr, "F6: %d check(s) failed\n", failures);
    return 1;
  }
  printf("F6: all checks passed\n");
  return 0;
}
