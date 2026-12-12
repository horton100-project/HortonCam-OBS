/*
 * Horton Cam – párosító QR-kód képe az OBS-forrásban
 * SPDX-License-Identifier: GPL-2.0-or-later
 */
#include "hc-qr.h"

#include <qrcodegen.hpp>
#include <util/bmem.h>
#include <cstring>
#include <exception>

extern "C" uint8_t *hc_qr_render(const char *text, uint32_t width, uint32_t height)
{
	if (!text || width < 64 || height < 64 || width > 8192 || height > 8192)
		return nullptr;
	try {
		const qrcodegen::QrCode qr = qrcodegen::QrCode::encodeText(text, qrcodegen::QrCode::Ecc::MEDIUM);
		const int n = qr.getSize();
		const int quiet = 4; /* kötelező fehér szegély modulokban */
		const uint32_t side = (width < height ? width : height) * 8 / 10;
		const int scale = (int)side / (n + 2 * quiet);
		if (scale < 1)
			return nullptr;
		const int total = (n + 2 * quiet) * scale;
		const int x0 = ((int)width - total) / 2 + quiet * scale;
		const int y0 = ((int)height - total) / 2 + quiet * scale;

		const size_t bytes = (size_t)width * height * 4;
		uint8_t *img = static_cast<uint8_t *>(bmalloc(bytes));
		std::memset(img, 0xFF, bytes); /* fehér, átlátszatlan */

		for (int y = 0; y < n; y++) {
			for (int x = 0; x < n; x++) {
				if (!qr.getModule(x, y))
					continue;
				for (int dy = 0; dy < scale; dy++) {
					uint8_t *row = img + ((size_t)(y0 + y * scale + dy) * width + (size_t)(x0 + x * scale)) * 4;
					for (int dx = 0; dx < scale; dx++) {
						row[dx * 4 + 0] = 0;
						row[dx * 4 + 1] = 0;
						row[dx * 4 + 2] = 0;
						row[dx * 4 + 3] = 0xFF;
					}
				}
			}
		}
		return img;
	} catch (const std::exception &) {
		return nullptr;
	}
}
