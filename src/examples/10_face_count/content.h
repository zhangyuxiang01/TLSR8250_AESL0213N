#pragma once
/* 版面文字内容：由刷机工具的「内容编辑」自动生成，也可手改后重新编译
 * 改完执行：.\build.ps1 -Target sched  或  -Target park
 */

/* -------- 课程表：6 行 × 5 列（周一~周五），空串表示没课 -------- */
static const char *const SCHED_TXT[6][5] = {
    {"语文", "数学", "英语", "物理", "化学"},
    {"数学", "英语", "语文", "化学", "体育"},
    {"英语", "物理", "数学", "语文", "自习"},
    {"自习", "化学", "物理", "英语", "数学"},
    {"", "", "", "", ""},
    {"", "", "", "", ""},
};

/* -------- 停车牌 -------- */
#define PARK_TITLE  "临时停车"
#define PARK_SUB    "请多关照"
#define PARK_LABEL  "挪车电话"
#define PARK_PHONE  "138 0000 0000"
#define PARK_L1     "挡住您的车"
#define PARK_L2     "马上挪车"
#define PARK_L3     "感谢理解"
