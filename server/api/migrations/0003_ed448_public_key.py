# Copyright (c) 2026 Ram Shanker; licensed under GNU AGPL-3.0-or-later (with contributors from 2026)
# SPDX-License-Identifier: AGPL-3.0-or-later
from django.db import migrations, models


class Migration(migrations.Migration):

    dependencies = [
        ("api", "0002_reportgpu_reportmonitor"),
    ]

    operations = [
        migrations.AlterField(
            model_name="installation",
            name="public_key",
            field=models.CharField(max_length=128, unique=True),
        ),
    ]
