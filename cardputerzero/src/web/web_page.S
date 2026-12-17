/* SPDX-License-Identifier: MIT */
    .section .rodata
    .global web_page, web_page_end, web_icon, web_icon_end
web_page:
    .incbin WEB_PAGE
web_page_end:
web_icon:
    .incbin WEB_ICON
web_icon_end:
    .section .note.GNU-stack,"",%progbits
