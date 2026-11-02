"""End-to-end Django API/security checks using the production URLs and worker.

Run from bookstore with its backend virtualenv:
  PYTHONPATH="$PWD" DJANGO_DEBUG=1 python backend/manage.py test qa -v 2
The runner creates an isolated database and private temporary media per test.
"""
from __future__ import annotations

from datetime import timedelta
from io import StringIO
import json
from pathlib import Path
import tempfile
import uuid

from django.contrib.auth import get_user_model
from django.core.management import call_command
from django.core.files.uploadedfile import SimpleUploadedFile
from django.test import Client, TestCase, override_settings
from django.utils import timezone

from library.models import Content, Device, Job, Manifest, Membership, Receipt, Subscription, Tenant
from qa.fixtures import epub_bytes, traversal_zip_bytes, zip_bomb_bytes

BASE = "/api/v1/"
TEST_PASSWORD = "Qa-Temporary-Password-7x!"


def response_bytes(response):
    if response.streaming:
        try:
            return b"".join(response.streaming_content)
        finally:
            response.close()
    return response.content


@override_settings(
    PASSWORD_HASHERS=["django.contrib.auth.hashers.MD5PasswordHasher"],
    ALLOWED_HOSTS=["testserver", "localhost", "127.0.0.1"],
    SECURE_SSL_REDIRECT=False,
    SESSION_COOKIE_SECURE=False,
    CSRF_COOKIE_SECURE=False,
)
class BookstoreAPITests(TestCase):
    def setUp(self):
        self.temp = tempfile.TemporaryDirectory(prefix="bookstore-api-qa-")
        self.addCleanup(self.temp.cleanup)
        root = Path(self.temp.name)
        (root / "media").mkdir()
        self.local_settings = override_settings(MEDIA_ROOT=root / "media", DATA_DIR=root)
        self.local_settings.enable()
        self.addCleanup(self.local_settings.disable)
        User = get_user_model()
        self.users = {
            name: User.objects.create_user(username="qa_" + name, password=TEST_PASSWORD)
            for name in ("owner", "editor", "reviewer", "member", "other", "reader", "stranger")
        }
        self.users["platform"] = User.objects.create_superuser("qa_platform", "qa@example.invalid", TEST_PASSWORD)
        self.a = Tenant.objects.create(name="QA Alpha Church", slug="qa-alpha")
        self.b = Tenant.objects.create(name="QA Beta Church", slug="qa-beta")
        for name, role in (("owner", "owner"), ("editor", "editor"), ("reviewer", "reviewer"), ("member", "member")):
            Membership.objects.create(user=self.users[name], tenant=self.a, role=role)
        Membership.objects.create(user=self.users["other"], tenant=self.b, role="owner")
        self.clients = {}
        for name, user in self.users.items():
            client = Client()
            client.force_login(user)
            self.clients[name] = client
        self.public = Client()

    def request(self, who, method, path, data=None, **headers):
        client = self.clients[who] if isinstance(who, str) else who
        return getattr(client, method)(BASE + path, data=json.dumps(data or {}), content_type="application/json", **headers)

    def assert_status(self, response, statuses):
        if isinstance(statuses, int):
            statuses = (statuses,)
        if response.status_code not in statuses:
            detail = "streaming response" if response.streaming else response.content[:1200]
            self.fail(f"HTTP {response.status_code} not in {statuses}: {detail}")
        return response

    def create_content(self, who="owner", **changes):
        data = dict(tenant=self.a.id, kind="announcement", title="QA announcement", body="这是本教会的授权公告。", license_holder="QA Test Authors", license_declaration="Synthetic QA fixture; permitted test redistribution.", audience="public", metadata={})
        data.update(changes)
        response = self.request(who, "post", "contents/", data)
        self.assert_status(response, 201)
        return response.json()

    def workflow(self, item, who="owner"):
        for action in ("submit", "approve", "publish"):
            self.assert_status(self.request(who, "post", f"contents/{item['id']}/{action}/"), (200, 201))
        return self.clients[who].get(BASE + f"contents/{item['id']}/").json()

    def items(self, response):
        self.assert_status(response, 200)
        body = response.json()
        return body if isinstance(body, list) else body["results"]

    def run_worker(self):
        output = StringIO()
        call_command("process_jobs", once=True, stdout=output, stderr=output)

    def upload(self, item, name="book.txt", body=None, who="owner"):
        if body is None:
            body = "第一章 QA\n这是真实转换测试的中文正文。\n".encode()
        return self.clients[who].post(BASE + f"contents/{item['id']}/upload/", {"file": SimpleUploadedFile(name, body)})

    def book(self, name="book.txt", body=None, **changes):
        item = self.create_content(kind="book", **changes)
        queued = self.upload(item, name, body)
        self.assert_status(queued, (200, 201, 202))
        self.run_worker()
        job = Job.objects.get(pk=queued.json()["job"]["id"])
        self.assertEqual(job.status, "succeeded", f"{job.error_code}: {job.error}")
        item = self.clients["owner"].get(BASE + f"contents/{item['id']}/").json()
        self.assertTrue(item["artifact_url"])
        self.assertEqual(item["profile"], "EPB-TEXT/1.0-RAW")
        return item

    def device(self, who="reader", **changes):
        data = dict(name="QA Device", serial="qa-" + uuid.uuid4().hex, capabilities={"profiles": ["EPB-TEXT/1.0-RAW", "FRAME-JPEG/1.0"]})
        data.update(changes)
        response = self.request(who, "post", "devices/", data)
        self.assert_status(response, 201)
        body = response.json()
        self.assertTrue(body.get("token"))
        return body

    def manifest(self, device):
        response = self.public.get(BASE + "device/manifest/", HTTP_AUTHORIZATION="Bearer " + device["token"])
        self.assert_status(response, 200)
        return response.json()

    def subscribe(self, who="reader", tenant=None, channels=None):
        response = self.request(who, "post", "subscriptions/", {"tenant": (tenant or self.a).id, "channels": channels or ["book", "announcement", "frame"]})
        self.assert_status(response, (200, 201))
        return response.json()

    def real_session(self, who):
        """Exercise auth endpoint/CSRF/session middleware, not DRF force_authenticate."""
        client = Client(enforce_csrf_checks=True)
        token = client.get(BASE + "auth/csrf/").json()["csrfToken"]
        response = self.request(client, "post", "auth/login/", {"username": self.users[who].username, "password": TEST_PASSWORD}, HTTP_X_CSRFTOKEN=token)
        self.assert_status(response, 200)
        return client

    def test_health_is_real_database_readiness_without_secrets(self):
        response = self.public.get(BASE + "health/")
        self.assert_status(response, 200)
        self.assertIn(response.json()["status"], ("ok", "healthy"))
        text = response.content.decode().lower()
        for forbidden in ("secret_key", "password", "token_hash"):
            self.assertNotIn(forbidden, text)

    def test_registration_login_logout_require_csrf_and_rotate_session(self):
        client = Client(enforce_csrf_checks=True)
        data = {"username": "qa_new_reader", "password": TEST_PASSWORD, "email": "qa-new@example.invalid"}
        self.assert_status(self.request(client, "post", "auth/register/", data), 403)
        token = client.get(BASE + "auth/csrf/").json()["csrfToken"]
        response = self.request(client, "post", "auth/register/", data, HTTP_X_CSRFTOKEN=token)
        self.assert_status(response, (200, 201))
        rotated = response.json()["csrfToken"]
        self.assertNotEqual(token, rotated)
        me = client.get(BASE + "auth/me/")
        self.assert_status(me, 200)
        self.assertEqual(me.json()["username"], data["username"])
        self.assertFalse(me.json()["is_platform_admin"])
        self.assertEqual(me.json()["memberships"], [])
        self.assert_status(self.request(client, "post", "auth/logout/"), 403)
        self.assert_status(self.request(client, "post", "auth/logout/", HTTP_X_CSRFTOKEN=rotated), (200, 204))
        self.assert_status(client.get(BASE + "auth/me/"), (401, 403))
        token = client.get(BASE + "auth/csrf/").json()["csrfToken"]
        response = self.request(client, "post", "auth/login/", data, HTTP_X_CSRFTOKEN=token)
        self.assert_status(response, 200)
        self.assert_status(client.get(BASE + "auth/me/"), 200)

    def test_login_bruteforce_is_rate_limited(self):
        client = Client(enforce_csrf_checks=True)
        token = client.get(BASE + "auth/csrf/").json()["csrfToken"]
        statuses = []
        for _ in range(25):
            response = self.request(client, "post", "auth/login/", {"username": "qa_nonexistent", "password": "deliberately-wrong"}, HTTP_X_CSRFTOKEN=token)
            statuses.append(response.status_code)
            if response.status_code == 429:
                break
        self.assertIn(429, statuses, f"No throttle after {len(statuses)} attempts: {statuses}")

    def test_cross_origin_session_write_is_rejected_even_with_a_valid_token(self):
        client = self.real_session("reader")
        token = client.get(BASE + "auth/csrf/").json()["csrfToken"]
        response = self.request(client, "post", "subscriptions/", {"tenant": self.a.id, "channels": ["book"]}, HTTP_X_CSRFTOKEN=token, HTTP_ORIGIN="https://foreign-origin.invalid")
        self.assert_status(response, 403)
        self.assertFalse(Subscription.objects.filter(user=self.users["reader"]).exists())

    def test_auth_nonobject_deep_and_oversized_json_are_bounded(self):
        client = Client(enforce_csrf_checks=True)
        token = client.get(BASE + "auth/csrf/").json()["csrfToken"]
        cases = {"array": "[]", "null": "null", "string": '"not-an-object"', "deep": '{"nested":' + "[" * 12000 + "0" + "]" * 12000 + "}", "oversized": json.dumps({"payload": "x" * (513 * 1024)})}
        for path in ("auth/login/", "auth/register/"):
            for category, raw in cases.items():
                with self.subTest(path=path, category=category):
                    response = client.post(BASE + path, data=raw, content_type="application/json", HTTP_X_CSRFTOKEN=token)
                    self.assert_status(response, (400, 413))

    def test_anonymous_cannot_create_content_or_accounts(self):
        self.assert_status(self.request(self.public, "post", "contents/", {"tenant": self.a.id, "title": "unauthorized"}), (401, 403))
        self.assert_status(self.request("owner", "post", "platform/accounts/", {"username": "evil", "password": TEST_PASSWORD}), (401, 403))
        self.assert_status(self.request("reader", "post", "tenants/", {"name": "evil", "slug": "evil"}), (401, 403))

    def test_tenant_drafts_and_write_operations_are_isolated(self):
        item = self.create_content(title="QA PRIVATE ALPHA DRAFT")
        for who in (self.public, self.clients["other"], self.clients["reader"]):
            for suffix in ("", "?status=draft", "?manage=1", f"?tenant={self.a.id}"):
                response = who.get(BASE + "contents/" + suffix)
                if response.status_code == 200:
                    self.assertNotIn(item["title"], response.content.decode())
                else:
                    self.assert_status(response, (401, 403))
            self.assert_status(who.get(BASE + f"contents/{item['id']}/"), (401, 403, 404))
        self.assert_status(self.request("other", "patch", f"contents/{item['id']}/", {"title": "overwrite"}), (403, 404))
        self.assert_status(self.request("other", "post", f"contents/{item['id']}/publish/"), (403, 404))
        self.assert_status(self.request("owner", "post", "contents/", {"tenant": self.b.id, "kind": "announcement", "title": "spoof", "license_holder": "QA", "license_declaration": "QA"}), (403, 404))

    def test_editor_cannot_publish_or_promote_themselves(self):
        item = self.create_content("editor")
        self.assert_status(self.request("editor", "post", f"contents/{item['id']}/submit/"), 200)
        for action in ("approve", "publish"):
            self.assert_status(self.request("editor", "post", f"contents/{item['id']}/{action}/"), (403, 404))
        self.assert_status(self.request("editor", "post", f"tenants/{self.a.id}/members/", {"username": self.users["editor"].username, "role": "owner"}), (403, 404))
        membership = Membership.objects.get(user=self.users["editor"], tenant=self.a)
        self.assertEqual(membership.role, "editor")

    def test_last_owner_cannot_be_removed(self):
        membership = Membership.objects.get(user=self.users["owner"], tenant=self.a)
        response = self.clients["owner"].delete(BASE + f"tenants/{self.a.id}/members/{membership.id}/")
        self.assert_status(response, (400, 403, 409))
        self.assertTrue(Membership.objects.filter(pk=membership.id, role="owner").exists())

    def test_publication_schedule_expiry_and_withdrawal_are_enforced(self):
        future = self.workflow(self.create_content(title="QA FUTURE HIDDEN", publish_at=(timezone.now() + timedelta(days=1)).isoformat()))
        expired = self.workflow(self.create_content(title="QA EXPIRED HIDDEN", expires_at=(timezone.now() + timedelta(days=1)).isoformat()))
        Content.objects.filter(pk=expired["id"]).update(publish_at=timezone.now() - timedelta(days=2), expires_at=timezone.now() - timedelta(days=1))
        live = self.workflow(self.create_content(title="QA LIVE PUBLIC"))
        for path in ("contents/", "contents/?status=published", f"contents/?tenant={self.a.id}"):
            results = self.items(self.public.get(BASE + path))
            ids = [row["id"] for row in results]
            self.assertIn(live["id"], ids)
            self.assertNotIn(future["id"], ids)
            self.assertNotIn(expired["id"], ids)
        for hidden in (future, expired):
            self.assert_status(self.public.get(BASE + f"contents/{hidden['id']}/"), (403, 404))
        self.assert_status(self.request("owner", "patch", f"contents/{live['id']}/", {"body": "silent change"}), (400, 403, 409))
        self.assert_status(self.request("owner", "post", f"contents/{live['id']}/withdraw/"), 200)
        self.assert_status(self.public.get(BASE + f"contents/{live['id']}/"), (403, 404))

    def test_subscription_is_personal_and_does_not_grant_membership(self):
        sub = self.subscribe()
        self.assertFalse(Membership.objects.filter(user=self.users["reader"], tenant=self.a).exists())
        self.assertEqual(self.items(self.clients["stranger"].get(BASE + "subscriptions/")), [])
        self.assert_status(self.clients["stranger"].delete(BASE + f"subscriptions/{sub['id']}/"), (403, 404))
        self.assert_status(self.clients["reader"].delete(BASE + f"subscriptions/{sub['id']}/"), (200, 204))
        self.assertFalse(Subscription.objects.filter(pk=sub["id"]).exists())

    def test_public_payload_hides_internal_workflow_fields(self):
        marker = "QA_INTERNAL_WORKFLOW_NOTE_DO_NOT_DISCLOSE"
        item = self.workflow(self.create_content(metadata={"footer": "公开页脚", "internal_note": marker}, license_declaration=marker))
        Content.objects.filter(pk=item["id"]).update(review_reason=marker, warnings=[marker])
        for client in (self.public, self.clients["reader"], self.clients["member"], self.clients["other"]):
            with self.subTest(actor=client):
                response = client.get(BASE + f"contents/{item['id']}/")
                self.assert_status(response, 200)
                self.assertNotIn(marker, response.content.decode())
                for field in ("review_reason", "source_url", "license_declaration", "warnings"):
                    self.assertNotIn(field, response.json())
                self.assertEqual(response.json()["metadata"], {"footer": "公开页脚"})
                listing = client.get(BASE + "contents/?status=published")
                self.assert_status(listing, 200)
                self.assertNotIn(marker, listing.content.decode())
        owner = self.clients["owner"].get(BASE + f"contents/{item['id']}/")
        self.assert_status(owner, 200)
        self.assertEqual(owner.json()["license_declaration"], marker)
        self.assertEqual(owner.json()["review_reason"], marker)
        self.assertEqual(owner.json()["metadata"]["internal_note"], marker)

    def test_txt_real_conversion_and_checked_download(self):
        item = self.book()
        owner = self.real_session("owner")
        response = owner.get(BASE + f"contents/{item['id']}/artifact/")
        self.assert_status(response, 200)
        self.assertGreater(len(response_bytes(response)), 64)
        self.assert_status(self.public.get(BASE + f"contents/{item['id']}/artifact/"), (401, 403, 404))
        item = self.workflow(item)
        response = self.public.get(item["artifact_url"])
        self.assert_status(response, 200)
        artifact = response_bytes(response)
        # The API must deliver the actual artifact, not an HTML fallback or source.
        self.assertGreater(len(artifact), 64)
        self.assertEqual(len(item["file_sha256"]), 64)
        import hashlib
        self.assertEqual(hashlib.sha256(artifact).hexdigest(), item["file_sha256"])
        self.assert_status(self.public.get(BASE + f"contents/{item['id']}/source/"), (401, 403, 404))

    def test_real_session_cookie_authorizes_private_subscriber_download(self):
        item = self.workflow(self.book(audience="subscribers"))
        reader = self.real_session("reader")
        self.assert_status(reader.get(item["artifact_url"]), (403, 404))
        self.subscribe()
        response = reader.get(item["artifact_url"])
        self.assert_status(response, 200)
        self.assertGreater(len(response_bytes(response)), 64)
        self.assert_status(self.request("owner", "post", f"contents/{item['id']}/withdraw/"), 200)
        self.assert_status(reader.get(item["artifact_url"]), (403, 404))

    def test_epub_real_conversion(self):
        item = self.book("qa.epub", epub_bytes())
        self.assertTrue(item["package_sha256"])
        self.assertIn("中文", item.get("preview", ""))

    def test_epb_is_validated_and_not_merely_renamed(self):
        original = self.book()
        package = Path(Content.objects.get(pk=original["id"]).artifact.path).read_bytes()
        uploaded = self.book("already-prepared.epb", package, title="QA existing EPB")
        self.assertEqual(uploaded["file_sha256"], original["file_sha256"])
        self.assertNotEqual(uploaded["file_sha256"], uploaded["package_sha256"])
        broken = bytearray(package)
        broken[-1] ^= 1
        item = self.create_content(kind="book", title="QA tampered EPB")
        response = self.upload(item, "tampered.epb", bytes(broken))
        self.assert_status(response, (200, 201, 202))
        self.run_worker()
        self.assertEqual(Job.objects.get(pk=response.json()["job"]["id"]).status, "failed")
        self.assertFalse(Content.objects.get(pk=item["id"]).artifact)

    def test_bad_zip_bomb_and_traversal_never_publish(self):
        for name, body in (("bad.epub", b"not a zip archive"), ("bomb.epub", zip_bomb_bytes()), ("traversal.epub", traversal_zip_bytes())):
            with self.subTest(name=name):
                item = self.create_content(kind="book", title=name)
                response = self.upload(item, name, body)
                if response.status_code in (200, 201, 202):
                    self.run_worker()
                    job = Job.objects.get(pk=response.json()["job"]["id"])
                    self.assertEqual(job.status, "failed", job.result)
                    item_now = Content.objects.get(pk=item["id"])
                    self.assertFalse(item_now.artifact)
                    self.assertNotEqual(item_now.status, "published")
                else:
                    self.assert_status(response, (400, 413, 422))
                self.assert_status(self.request("owner", "post", f"contents/{item['id']}/publish/"), (400, 403, 409))
        self.assertEqual(list(Path(self.temp.name).rglob("outside.txt")), [])

    @override_settings(BOOKSTORE_MAX_UPLOAD_BYTES=128)
    def test_oversized_upload_is_rejected_before_job(self):
        item = self.create_content(kind="book")
        response = self.upload(item, "too-large.txt", b"x" * 129)
        self.assert_status(response, (400, 413))
        self.assertFalse(Job.objects.filter(content_id=item["id"]).exists())

    def test_failed_job_can_retry_without_automatic_publish(self):
        item = self.create_content(kind="book")
        response = self.upload(item, "bad.epub", b"bad zip")
        self.assert_status(response, (200, 201, 202))
        self.run_worker()
        job_id = response.json()["job"]["id"]
        self.assertEqual(Job.objects.get(pk=job_id).status, "failed")
        self.assert_status(self.request("other", "post", f"jobs/{job_id}/retry/"), (403, 404))
        retry = self.request("owner", "post", f"jobs/{job_id}/retry/")
        self.assert_status(retry, (200, 201, 202))
        self.run_worker()
        self.assertFalse(Content.objects.get(pk=item["id"]).artifact)
        self.assertNotEqual(Content.objects.get(pk=item["id"]).status, "published")
        repaired = self.upload(item, "repaired.txt", "第一章\n失败后修正的有效原稿。".encode())
        self.assert_status(repaired, (200, 201, 202))
        self.run_worker()
        self.assertEqual(Job.objects.get(pk=repaired.json()["job"]["id"]).status, "succeeded")
        self.assertTrue(Content.objects.get(pk=item["id"]).artifact)

    def test_queued_job_cancellation_and_stale_recovery(self):
        item = self.create_content(kind="book")
        response = self.upload(item)
        self.assert_status(response, (200, 201, 202))
        job_id = response.json()["job"]["id"]
        self.assert_status(self.request("owner", "post", f"jobs/{job_id}/cancel/"), (200, 202))
        self.run_worker()
        self.assertEqual(Job.objects.get(pk=job_id).status, "cancelled")
        response = self.upload(item)
        self.assert_status(response, (200, 201, 202))
        job_id = response.json()["job"]["id"]
        Job.objects.filter(pk=job_id).update(status="running", started_at=timezone.now() - timedelta(hours=2), heartbeat_at=timezone.now() - timedelta(hours=2))
        self.run_worker()
        self.assertNotEqual(Job.objects.get(pk=job_id).status, "running", "A stale worker lease remained permanently running")

    def test_frame_render_and_restricted_artifact(self):
        item = self.create_content(kind="frame", title="QA frame", audience="members", metadata={"title": "主日欢迎", "subtitle": "QA", "footer": "测试内容"})
        response = self.request("owner", "post", f"contents/{item['id']}/render/")
        self.assert_status(response, (200, 201, 202))
        self.run_worker()
        job = Job.objects.get(pk=response.json()["job"]["id"])
        self.assertEqual(job.status, "succeeded", job.error)
        item = self.workflow(item)
        self.assert_status(self.public.get(item["artifact_url"]), (401, 403, 404))
        self.assert_status(self.clients["other"].get(item["artifact_url"]), (403, 404))
        response = self.clients["member"].get(item["artifact_url"])
        self.assert_status(response, 200)
        from PIL import Image
        import io
        image = Image.open(io.BytesIO(response_bytes(response)))
        self.assertEqual(image.format, "JPEG")
        self.assertEqual(image.size, (1872, 1404))
        self.assertNotIn("progressive", image.info)

    def test_device_tokens_are_scoped_hashed_and_rotatable(self):
        device = self.device()
        row = Device.objects.get(pk=device["id"])
        self.assertNotEqual(row.token_hash, device["token"])
        self.assertEqual(len(row.token_hash), 64)
        for path in ("contents/?manage=1", "devices/", "platform/accounts/"):
            response = self.public.get(BASE + path, HTTP_AUTHORIZATION="Bearer " + device["token"])
            if response.status_code == 200:
                self.assertEqual(self.items(response), [], "A device token exposed a management listing")
            else:
                self.assert_status(response, (401, 403))
        listing = self.clients["reader"].get(BASE + "devices/")
        self.assertNotIn(device["token"], listing.content.decode())
        self.assertNotIn("token_hash", listing.content.decode())
        self.assert_status(self.request("stranger", "post", f"devices/{device['id']}/rotate-token/"), (403, 404))
        rotated = self.request("reader", "post", f"devices/{device['id']}/rotate-token/")
        self.assert_status(rotated, 200)
        self.assertNotEqual(rotated.json()["token"], device["token"])
        self.assert_status(self.public.get(BASE + "device/manifest/", HTTP_AUTHORIZATION="Bearer " + device["token"]), (401, 403))

    def test_optional_device_serial_empty_or_omitted_generates_unique_identity(self):
        created = []
        for extra in ({"serial": ""}, {}):
            with self.subTest(serial="empty" if extra else "omitted"):
                response = self.request("reader", "post", "devices/", {"name": "QA optional serial", "capabilities": {"profiles": ["EPB-TEXT/1.0-RAW"]}, **extra})
                self.assert_status(response, 201)
                data = response.json()
                self.assertTrue(data["serial"])
                self.assertFalse(data["firmware_connected"])
                row = Device.objects.get(pk=data["id"])
                self.assertEqual(row.serial, data["serial"])
                self.assertNotEqual(row.token_hash, data["token"])
                self.assertEqual(len(row.token_hash), 64)
                self.assertNotIn("token_hash", data)
                created.append(data)
        self.assertNotEqual(created[0]["serial"], created[1]["serial"])
        listing = self.clients["reader"].get(BASE + "devices/")
        for data in created:
            self.assertNotIn(data["token"], listing.content.decode())

    def test_manifest_subscription_scope_and_withdrawal_invalidation(self):
        item = self.workflow(self.book(audience="subscribers"))
        device = self.device()
        self.assertEqual(self.manifest(device)["assets"], [])
        sub = self.subscribe(channels=["book"])
        manifest = self.manifest(device)
        asset = next(asset for asset in manifest["assets"] if asset["content_id"] == item["id"])
        self.assertEqual(asset["origin_tenant_id"], self.a.id)
        self.assert_status(self.public.get(asset["download_url"], HTTP_AUTHORIZATION="Bearer " + device["token"]), 200)
        foreign = self.device("stranger")
        self.assert_status(self.public.get(asset["download_url"], HTTP_AUTHORIZATION="Bearer " + foreign["token"]), (403, 404))
        self.assert_status(self.clients["reader"].delete(BASE + f"subscriptions/{sub['id']}/"), (200, 204))
        self.assert_status(self.public.get(asset["download_url"], HTTP_AUTHORIZATION="Bearer " + device["token"]), (403, 404))
        after = self.manifest(device)
        self.assertEqual(after["assets"], [])
        self.assertNotEqual(after["revision"], manifest["revision"])
        self.subscribe(channels=["book"])
        current = self.manifest(device)
        self.assert_status(self.request("owner", "post", f"contents/{item['id']}/withdraw/"), 200)
        self.assert_status(self.public.get(asset["download_url"], HTTP_AUTHORIZATION="Bearer " + device["token"]), (403, 404))
        self.assertEqual(self.manifest(device)["assets"], [])

    def test_receipt_replay_hash_scope_and_manifest_expiry(self):
        item = self.workflow(self.book(audience="subscribers"))
        self.subscribe(channels=["book"])
        device = self.device()
        manifest = self.manifest(device)
        asset = next(asset for asset in manifest["assets"] if asset["content_id"] == item["id"])
        event = {"manifest_id": manifest["manifest_id"], "content_id": item["id"], "artifact_sha256": asset["file_sha256"], "status": "downloaded", "event_id": str(uuid.uuid4())}
        auth = {"HTTP_AUTHORIZATION": "Bearer " + device["token"]}
        one = self.request(self.public, "post", "device/receipts/", event, **auth)
        self.assert_status(one, (200, 201))
        replay = self.request(self.public, "post", "device/receipts/", event, **auth)
        self.assert_status(replay, 200)
        self.assertEqual(Receipt.objects.filter(device_id=device["id"], event_id=event["event_id"]).count(), 1)
        self.assert_status(self.request(self.public, "post", "device/receipts/", {**event, "status": "applied"}, **auth), (400, 409))
        self.assert_status(self.request(self.public, "post", "device/receipts/", {**event, "event_id": str(uuid.uuid4()), "artifact_sha256": "0" * 64}, **auth), (400, 403, 409))
        foreign = self.device("stranger")
        self.assert_status(self.request(self.public, "post", "device/receipts/", {**event, "event_id": str(uuid.uuid4())}, HTTP_AUTHORIZATION="Bearer " + foreign["token"]), (400, 403, 404))
        self.assert_status(self.clients["stranger"].get(BASE + f"devices/{device['id']}/receipts/"), (403, 404))
        Manifest.objects.filter(pk=manifest["manifest_id"]).update(valid_until=timezone.now() - timedelta(seconds=1))
        # Strict current-grant MVP: new late events are refused, but an already
        # acknowledged event remains idempotent and cannot be mutated on replay.
        self.assert_status(self.request(self.public, "post", "device/receipts/", event, **auth), 200)
        self.assert_status(self.request(self.public, "post", "device/receipts/", {**event, "status": "applied"}, **auth), 409)
        self.assert_status(self.request(self.public, "post", "device/receipts/", {**event, "event_id": str(uuid.uuid4())}, **auth), (400, 403, 409, 410))
        self.assert_status(self.public.get(asset["download_url"], **auth), (403, 404, 410))

    def test_malformed_inputs_fail_as_client_errors_not_server_errors(self):
        # Categories, not duplicated implementation branches: JSON types, IDs,
        # opaque credentials, UUIDs and digests at the trust boundary.
        csrf_client = Client(enforce_csrf_checks=True)
        token = csrf_client.get(BASE + "auth/csrf/").json()["csrfToken"]
        for password in ({"nested": "not a password"}, ["not", "a password"], None):
            with self.subTest(password_type=type(password).__name__):
                response = self.request(csrf_client, "post", "auth/login/", {"username": "qa_reader", "password": password}, HTTP_X_CSRFTOKEN=token)
                self.assert_status(response, (400, 401, 403))
        response = self.request("owner", "post", "contents/", {"tenant": {"id": self.a.id}, "kind": "announcement", "title": "malformed", "body": "QA", "license_holder": "QA", "license_declaration": "QA"})
        self.assert_status(response, (400, 403, 404))
        with self.subTest(id_type="non_integer_membership"):
            self.assert_status(self.clients["owner"].delete(BASE + f"tenants/{self.a.id}/members/not-an-integer/"), (400, 404))
        with self.subTest(credential="oversized_bearer"):
            self.assert_status(self.public.get(BASE + "device/manifest/", HTTP_AUTHORIZATION="Bearer " + "x" * 5000), (400, 401, 403))
        device = self.device()
        for changed in ({"manifest_id": "not-a-uuid"}, {"event_id": "not-a-uuid"}, {"artifact_sha256": {"sha256": "bad"}}):
            with self.subTest(receipt=tuple(changed)):
                data = {"manifest_id": str(uuid.uuid4()), "content_id": 999999, "event_id": str(uuid.uuid4()), "artifact_sha256": "0" * 64, "status": "downloaded", **changed}
                response = self.request(self.public, "post", "device/receipts/", data, HTTP_AUTHORIZATION="Bearer " + device["token"])
                self.assert_status(response, (400, 403, 404))
