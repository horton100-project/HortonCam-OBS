/*
 * Horton Cam mag – az mDNS-tábla tesztje (minden platform ezt használja)
 * SPDX-License-Identifier: GPL-2.0-or-later
 */
#include "hc-test.h"
#include "../src/hc-mdns-table.h"

#define S (1000000000ULL)

int main(void)
{
	struct hc_mdns_hit h[8];
	hc_mdns_table_init();

	/* napi azonosítók: 16 hex karakterenként; kis-nagybetű nem számít */
	hc_mdns_table_store("HortonCam-a1", "192.168.1.10", 47110, "aaaaaaaaaaaaaaaaBBBBBBBBBBBBBBBB", NULL, 100 * S);
	CHECK(hc_mdns_table_find("t", "bbbbbbbbbbbbbbbb", h, 8, 101 * S) == 1);
	CHECK_STR(h[0].ip, "192.168.1.10");
	CHECK(h[0].port == 47110);
	CHECK(hc_mdns_table_find("t", "aaaaaaaaaaaaaaaa", h, 8, 101 * S) == 1);
	/* eltolt részlet nem találat (csak 16-os határon) */
	CHECK(hc_mdns_table_find("t", "aaaaaaaaBBBBBBBB", h, 8, 101 * S) == 0);
	CHECK(hc_mdns_table_find("t", "short", h, 8, 101 * S) == 0);

	/* párosítási azonosító; veszélyes karakterek kiszűrve */
	hc_mdns_table_store("HortonCam-b2", "192.168.1.11", 47110, NULL, "AbC_-.x\n;rm", 100 * S);
	CHECK(hc_mdns_table_find("pr", "AbC_-.xrm", h, 8, 101 * S) == 1);
	CHECK(hc_mdns_table_find("pr", "", h, 8, 101 * S) == 0);

	/* ugyanaz a példány (más kis-nagybetűvel) felülírja, nem duplikál */
	hc_mdns_table_store("hortoncam-A1", "192.168.1.12", 47111, "cccccccccccccccc", NULL, 102 * S);
	CHECK(hc_mdns_table_find("t", "aaaaaaaaaaaaaaaa", h, 8, 103 * S) == 0);
	CHECK(hc_mdns_table_find("t", "cccccccccccccccc", h, 8, 103 * S) == 1 && h[0].port == 47111);

	/* viszlát: törlés */
	hc_mdns_table_remove("HORTONCAM-a1");
	CHECK(hc_mdns_table_find("t", "cccccccccccccccc", h, 8, 103 * S) == 0);

	/* elfelejtés cím alapján */
	hc_mdns_table_store("HortonCam-c3", "10.0.0.5", 5000, "dddddddddddddddd", NULL, 100 * S);
	hc_mdns_table_forget("10.0.0.5", 5000);
	CHECK(hc_mdns_table_find("t", "dddddddddddddddd", h, 8, 101 * S) == 0);

	/* lejárat (24 óra) */
	hc_mdns_table_store("HortonCam-d4", "10.0.0.6", 5000, "eeeeeeeeeeeeeeee", NULL, 100 * S);
	CHECK(hc_mdns_table_find("t", "eeeeeeeeeeeeeeee", h, 8, (100 + 24 * 3600 - 1) * S) == 1);
	CHECK(hc_mdns_table_find("t", "eeeeeeeeeeeeeeee", h, 8, (100 + 24 * 3600 + 1) * S) == 0);

	/* több találat ugyanarra (pl. hamis hirdetés is): mindet visszaadja, max-ig */
	hc_mdns_table_clear();
	for (int i = 0; i < 5; i++) {
		char name[32], ip[32];
		snprintf(name, sizeof(name), "HortonCam-x%d", i);
		snprintf(ip, sizeof(ip), "10.0.1.%d", i + 1);
		hc_mdns_table_store(name, ip, 47110, NULL, "PAIRID", 100 * S);
	}
	CHECK(hc_mdns_table_find("pr", "PAIRID", h, 8, 101 * S) == 5);
	CHECK(hc_mdns_table_find("pr", "PAIRID", h, 3, 101 * S) == 3);

	/* betelt tábla: a legrégebbi helyére kerül az új */
	hc_mdns_table_clear();
	for (int i = 0; i < HC_MDNS_MAX_ENTRIES; i++) {
		char name[32];
		snprintf(name, sizeof(name), "HortonCam-f%d", i);
		hc_mdns_table_store(name, "10.0.2.1", 47110, NULL, name + 10, (200 + (uint64_t)i) * S);
	}
	hc_mdns_table_store("HortonCam-new", "10.0.2.2", 47110, NULL, "new", 300 * S);
	CHECK(hc_mdns_table_find("pr", "new", h, 8, 301 * S) == 1);
	CHECK(hc_mdns_table_find("pr", "f0", h, 8, 301 * S) == 0); /* a legrégebbi kiesett */
	CHECK(hc_mdns_table_find("pr", "f1", h, 8, 301 * S) == 1);

	/* érvénytelen bemenet */
	hc_mdns_table_store(NULL, "1.2.3.4", 1, NULL, "z", 1);
	hc_mdns_table_store("x", "", 1, NULL, "z", 1);
	hc_mdns_table_store("x", "1111111111111111111111111111111111111111111111111.1", 1, NULL, "z", 1);
	CHECK(hc_mdns_table_find("pr", "z", h, 8, 2) == 0);
	TEST_END();
}
