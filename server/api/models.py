# Copyright (c) 2026 Ram Shanker; licensed under GNU AGPL-3.0-or-later (with contributors from 2026)
# SPDX-License-Identifier: AGPL-3.0-or-later

from django.db import models


class Installation(models.Model):
    """One installed copy of Vishwakarma, identified solely by its Ed448 public key.

    The public key is generated locally by the installer and carries no personally
    identifiable information."""
    public_key = models.CharField(max_length=128, unique=True)  # Base64 of 57 raw bytes (76 chars).
    first_seen = models.DateTimeField(auto_now_add=True)
    last_seen = models.DateTimeField(auto_now=True)
    app_version = models.BigIntegerField(default=0)

    def __str__(self):
        return self.public_key[:12]


class HardwareReport(models.Model):
    """System metrics snapshot. A new row arrives only when the client detects a change."""
    installation = models.ForeignKey(Installation, on_delete=models.CASCADE,
                                     related_name="hardware_reports")
    collected_utc = models.DateTimeField()
    received_utc = models.DateTimeField(auto_now_add=True)
    payload = models.JSONField()

    # Denormalized columns commonly used by the /api/stats dashboard.
    cpu_name = models.CharField(max_length=128, blank=True, default="")
    cpu_physical_cores = models.IntegerField(default=0)
    ram_total_mb = models.BigIntegerField(default=0)
    os_name = models.CharField(max_length=128, blank=True, default="")
    os_build = models.BigIntegerField(default=0)
    gpu_name = models.CharField(max_length=128, blank=True, default="")

    class Meta:
        indexes = [models.Index(fields=["installation", "-received_utc"])]


class ReportGpu(models.Model):
    """One graphics adapter of a HardwareReport. A machine with several GPUs produces several
    rows, each counted separately by the /api/stats aggregation."""
    report = models.ForeignKey(HardwareReport, on_delete=models.CASCADE, related_name="gpus")
    name = models.CharField(max_length=128, blank=True, default="")
    # PCI ids: the driver reports the same generic name ("AMD Radeon(TM) Graphics") for many
    # different chips, so the device id is what actually identifies the silicon.
    vendor_id = models.IntegerField(default=0)
    device_id = models.IntegerField(default=0)
    vram_mb = models.BigIntegerField(default=0)
    driver_version = models.CharField(max_length=32, blank=True, default="")
    discrete = models.BooleanField(default=False)


class ReportMonitor(models.Model):
    """One attached display of a HardwareReport, as configured when the report was collected."""
    report = models.ForeignKey(HardwareReport, on_delete=models.CASCADE, related_name="monitors")
    width_px = models.IntegerField(default=0)   # Physical pixels, not the DPI-scaled desktop size.
    height_px = models.IntegerField(default=0)
    refresh_hz = models.IntegerField(default=0)
    width_mm = models.IntegerField(default=0)   # Panel size from EDID; 0 when it exposes none.
    height_mm = models.IntegerField(default=0)


class UsageRecord(models.Model):
    """One 5 minute usage interval reported by a client."""
    installation = models.ForeignKey(Installation, on_delete=models.CASCADE,
                                     related_name="usage_records")
    client_row_id = models.BigIntegerField()  # UsageLog id in the client's local database.
    interval_start_utc = models.DateTimeField()
    interval_seconds = models.IntegerField(default=0)
    open_seconds = models.IntegerField(default=0)
    focus_seconds = models.IntegerField(default=0)
    left_clicks = models.BigIntegerField(default=0)
    middle_clicks = models.BigIntegerField(default=0)
    right_clicks = models.BigIntegerField(default=0)
    key_presses = models.BigIntegerField(default=0)
    ribbon_actions = models.JSONField(default=dict)  # {"commandId": count, ...}
    received_utc = models.DateTimeField(auto_now_add=True)

    class Meta:
        # A client only deletes rows after our acknowledgement, so retries can resend
        # the same client_row_id; the constraint makes ingestion idempotent.
        constraints = [
            models.UniqueConstraint(fields=["installation", "client_row_id"],
                                    name="unique_installation_client_row"),
        ]
        indexes = [models.Index(fields=["interval_start_utc"])]


class NewsLetterSubscription(models.Model):
    """Email newsletter subscription submitted from https://mv.ramshanker.in."""
    email = models.EmailField(max_length=254, unique=True)
    unsubscribe_token = models.CharField(max_length=64, unique=True)
    subscribed_utc = models.DateTimeField(auto_now_add=True)

    class Meta:
        db_table = "NewsLetterSubscriptions"

    def __str__(self):
        return self.email
