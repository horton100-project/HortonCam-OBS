/*
 * Horton Cam mag – alaptesztek: hex, base64url, szövegtisztítás, címek, párosítási HMAC, napi azonosító
 * A várt értékek független (Python hashlib/hmac/base64) számításból származnak.
 * SPDX-License-Identifier: GPL-2.0-or-later
 */
#include "hc-test.h"
#include "hc-net.h"
#include "hc-pair.h"
#include "hc-platform.h"
#include "hc-util.h"
#include "hc-client.h"

static void fill(uint8_t *p, size_t n, uint8_t start)
{
	for (size_t i = 0; i < n; i++)
		p[i] = (uint8_t)(start + i);
}

static void test_hex(void)
{
	uint8_t in[4] = {0x00, 0x7f, 0xa5, 0xff}, out[4];
	char h[9];
	hc_to_hex(in, 4, h);
	CHECK_STR(h, "007fa5ff");
	CHECK(hc_from_hex("007fa5ff", out, 4) && memcmp(in, out, 4) == 0);
	CHECK(!hc_from_hex("007FA5FF", out, 4)); /* csak kisbetű */
	CHECK(!hc_from_hex("007fa5f", out, 4));
	CHECK(!hc_from_hex("007fa5fg", out, 4));
	CHECK(!hc_from_hex(NULL, out, 4));
	CHECK(hc_be64((const uint8_t *)"\x01\x02\x03\x04\x05\x06\x07\x08") == 0x0102030405060708ULL);
	uint8_t other[4] = {0x00, 0x7f, 0xa5, 0xfe};
	CHECK(hc_ct_equal(in, in, 4));
	CHECK(!hc_ct_equal(in, other, 4));
}

static void test_b64(void)
{
	static const struct {
		const char *in;
		const char *out;
	} v[] = {{"", ""},           {"f", "Zg"},          {"fo", "Zm8"},         {"foo", "Zm9v"},
		 {"foob", "Zm9vYg"}, {"fooba", "Zm9vYmE"}, {"foobar", "Zm9vYmFy"}, {"\xfb\xff", "-_8"}};
	char buf[32];
	for (size_t i = 0; i < sizeof(v) / sizeof(v[0]); i++) {
		CHECK(hc_b64url((const uint8_t *)v[i].in, strlen(v[i].in), buf, sizeof(buf)));
		CHECK_STR(buf, v[i].out);
	}
	/* pontosan elég / eggyel kevesebb hely */
	CHECK(hc_b64url((const uint8_t *)"foo", 3, buf, 5));
	CHECK(!hc_b64url((const uint8_t *)"foo", 3, buf, 4));
}

static void test_clean(void)
{
	char out[16];
	hc_clean_str(out, sizeof(out), "ab\ncd\x7f");
	CHECK_STR(out, "ab?cd?");
	hc_clean_str(out, sizeof(out), NULL);
	CHECK_STR(out, "");
	/* "Árvíztűrő" – 6 bájtos helyre: a félbevágott ékezetes betű nem maradhat a végén */
	hc_clean_str(out, 6, "\xc3\x81rv\xc3\xadz");
	CHECK_STR(out, "\xc3\x81rv");
	hc_clean_str(out, 7, "\xc3\x81rv\xc3\xadz");
	CHECK_STR(out, "\xc3\x81rv\xc3\xad");
	/* 4 bájtos karakter (emoji) csonkolva */
	hc_clean_str(out, 4, "a\xf0\x9f\x98\x80");
	CHECK_STR(out, "a");
}

static void test_address(void)
{
	char ip[64];
	uint16_t port = 0;
	CHECK(hc_parse_address("192.168.1.20", ip, sizeof(ip), &port) && port == 47110);
	CHECK_STR(ip, "192.168.1.20");
	CHECK(hc_parse_address("10.0.0.5:5000", ip, sizeof(ip), &port) && port == 5000);
	CHECK(!hc_parse_address("10.0.0.5:0", ip, sizeof(ip), &port));
	CHECK(!hc_parse_address("10.0.0.5:65536", ip, sizeof(ip), &port));
	CHECK(!hc_parse_address("10.0.0.5:", ip, sizeof(ip), &port));
	CHECK(!hc_parse_address("10.0.0.5:1:2", ip, sizeof(ip), &port));
	CHECK(!hc_parse_address("example.com", ip, sizeof(ip), &port));
	CHECK(!hc_parse_address("256.1.1.1", ip, sizeof(ip), &port));
	CHECK(!hc_parse_address("", ip, sizeof(ip), &port));
	CHECK(!hc_parse_address("1.2.3.4", ip, 4, &port));
}

static void test_pair(void)
{
	uint8_t phone[32], pc[32], sec[16], id[8], out[32];
	fill(phone, 32, 0);
	fill(pc, 32, 32);
	fill(sec, 16, 0);
	fill(id, 8, 0);
	char hex[65];

	CHECK(hc_pair_proof(sec, HC_PAIR_LABEL_PC, id, pc, phone, out));
	hc_to_hex(out, 32, hex);
	CHECK_STR(hex, "eaf72631d605a1e6c4d6c52f4bdf9877cc7c9182aa6d1a113b0ba92825a5cb17");
	CHECK(hc_pair_proof(sec, HC_PAIR_LABEL_PHONE, id, phone, pc, out));
	hc_to_hex(out, 32, hex);
	CHECK_STR(hex, "9d123ffb8fced74dda820906d5977524f0ceca5908f084d40f5f167978c72dc4");

	char tag[17];
	CHECK(hc_day_tag_at(phone, pc, (time_t)1797206399, tag)); /* 2026-12-13 23:59:59 UTC */
	CHECK_STR(tag, "b1244915acae97a6");
	CHECK(hc_day_tag_at(phone, pc, (time_t)1797206399 - 86399, tag)); /* 2026-12-13 00:00:00 UTC */
	CHECK_STR(tag, "b1244915acae97a6");
	CHECK(hc_day_tag_at(phone, pc, (time_t)1797206400, tag)); /* másnap: más azonosító */
	CHECK(strcmp(tag, "b1244915acae97a6") != 0);

	char url[HC_PAIR_URL_MAX];
	CHECK(hc_pair_url(id, pc, sec, "DESKTOP-1", url, sizeof(url)));
	CHECK_STR(url, "hcam://pair?v=1&id=AAECAwQFBgc&pc=ICEiIyQlJicoKSorLC0uLzAxMjM0NTY3ODk6Ozw9Pj8"
		       "&s=AAECAwQFBgcICQoLDA0ODw&n=REVTS1RPUC0x");
	CHECK(!hc_pair_url(id, pc, sec, "DESKTOP-1", url, 40)); /* nem fér el: hiba, nem csonka URL */
	CHECK_STR(url, "");
}

static void test_view_helpers(void)
{
	CHECK(hc_view_mode_valid(HC_VIEW_AUTO) && hc_view_mode_valid(0) && hc_view_mode_valid(270));
	CHECK(!hc_view_mode_valid(45) && !hc_view_mode_valid(360));
	CHECK(hc_cam_id_valid("0") && hc_cam_id_valid("123456789012345"));
	CHECK(!hc_cam_id_valid("") && !hc_cam_id_valid(NULL) && !hc_cam_id_valid("1a") &&
	      !hc_cam_id_valid("1234567890123456"));
}

static void test_platform(void)
{
	uint8_t a[64] = {0}, b[64] = {0};
	CHECK(hc_random(a, sizeof(a)) && hc_random(b, sizeof(b)) && memcmp(a, b, 64) != 0);
	uint64_t t0 = hc_time_ns();
	hc_sleep_ms(20);
	uint64_t dt = hc_time_ns() - t0;
	CHECK(dt >= 15000000ULL && dt < 2000000000ULL);
	volatile long v = 5;
	CHECK(hc_atomic_inc(&v) == 6 && hc_atomic_dec(&v) == 5);
	CHECK(hc_atomic_cas(&v, 5, 9) && hc_atomic_load(&v) == 9 && !hc_atomic_cas(&v, 5, 1));
}

int main(void)
{
	test_hex();
	test_b64();
	test_clean();
	test_address();
	test_pair();
	test_view_helpers();
	test_platform();
	TEST_END();
}
