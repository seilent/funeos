#pragma once

#define CT_MAGIC 0x56534446u
#define CT_MAJOR 1
#define CT_MINOR 14
#define CT_HEADER 6
#define CT_VERSION 1u

#define CT_FLAG_REPLY 0x01
#define CT_FLAG_WANT 0x04

#define CT_MSG_HELLO 0x01
#define CT_MSG_PING 0x02
#define CT_MSG_QUIT 0x03
#define CT_MSG_SET_PREFS 0x13
#define CT_MSG_NOTICE 0x68
#define CT_MSG_BUFFER 0x78
#define CT_MSG_FRAME 0x79
#define CT_MSG_DONE 0x7a
#define CT_MSG_INPUT 0x7b
#define CT_MSG_CANCEL 0x7c
#define CT_MSG_PAUSE 0x7d
#define CT_MSG_RESUME 0x7e

#define CT_HELLO_MAGIC 1
#define CT_HELLO_MAJOR 2
#define CT_HELLO_MINOR 3
#define CT_HELLO_FEATURES 4
#define CT_HELLO_ID 5
#define CT_HELLO_VERSION 6
#define CT_QUIT_REASON 1
#define CT_NOTICE_TITLE 1
#define CT_NOTICE_TEXT 2
#define CT_PREFS_PREF 1
#define CT_PREF_KEY 1
#define CT_PREF_VALUE 2
#define CT_BUFFER_INDEX 1
#define CT_BUFFER_WIDTH 2
#define CT_BUFFER_HEIGHT 3
#define CT_BUFFER_STRIDE 4
#define CT_BUFFER_FORMAT 5
#define CT_FRAME_INDEX 1
#define CT_FRAME_X0 2
#define CT_FRAME_Y0 3
#define CT_FRAME_X1 4
#define CT_FRAME_Y1 5
#define CT_DONE_INDEX 1
#define CT_INPUT_KIND 1
#define CT_INPUT_X 2
#define CT_INPUT_Y 3
#define CT_INPUT_POINTER 4
#define CT_INPUT_MS 5
#define CT_INPUT_KEY 6
#define CT_INPUT_STEPS 7

#define CT_PIXEL_RGB565 0
#define CT_PIXEL_XRGB8888 1
