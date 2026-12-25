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
#include "drivers/goodixtls/goodix55x4.c" // concrete device type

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

int main(void) {
  FpiDeviceGoodixTls55X4 *gdev =
      g_object_new(fpi_device_goodixtls55x4_get_type(), NULL);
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

  // Close. On a fixture there is no USB device behind the FpDevice, so
  // g_usb_device_release_interface () fails with a non-fatal GLib critical
  // and no GError - expected and harmless here.
  GError *error = NULL;
  goodix_dev_deinit(dev, &error);
  g_clear_error(&error);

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

  g_clear_object(&priv->transfer_cancel_tkn);
  g_object_unref(gdev);

  if (failures) {
    fprintf(stderr, "F6: %d check(s) failed\n", failures);
    return 1;
  }
  printf("F6: all checks passed\n");
  return 0;
}
