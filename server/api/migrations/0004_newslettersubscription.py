# Copyright (c) 2027 Ram Shanker; licensed under GNU AGPL-3.0-or-later (with contributors from 2026)
# SPDX-License-Identifier: AGPL-3.0-or-later
from django.db import migrations, models


class Migration(migrations.Migration):

    dependencies = [
        ("api", "0003_ed448_public_key"),
    ]

    operations = [
        migrations.CreateModel(
            name="NewsLetterSubscription",
            fields=[
                ("id", models.BigAutoField(auto_created=True, primary_key=True, serialize=False, verbose_name="ID")),
                ("email", models.EmailField(max_length=254, unique=True)),
                ("unsubscribe_token", models.CharField(max_length=64, unique=True)),
                ("subscribed_utc", models.DateTimeField(auto_now_add=True)),
            ],
            options={
                "db_table": "NewsLetterSubscriptions",
            },
        ),
    ]
