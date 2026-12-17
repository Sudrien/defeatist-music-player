/* web_page.h -- page.html.gz and the Tab5's favicon.ico, put in the program
 * by web_page.S. SPDX-License-Identifier: MIT */
#pragma once

#include <cstddef>

extern "C" {
extern const unsigned char web_page[], web_page_end[], web_icon[], web_icon_end[];
}
#define web_page_size static_cast<size_t>(web_page_end - web_page)
#define web_icon_size static_cast<size_t>(web_icon_end - web_icon)
