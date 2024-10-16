#ifndef _SHEET_H_
#define _SHEET_H_

#include "../include.h"

#define MAX_SHEET       256

// 系统图层类型
enum SystemSheetType {
    FixedSheetType,  // 固定图层
    MovableSheetType,  // 可移动图层
    TopSheetType  // 最顶层图层
};


enum SystemSheetColorType {
    NoAlpha,
    NeedAlpha
};

struct SHEET {
    VOID *buffer;
    UINT32 bx, by;
    UINT32 width, height;
    UINT32 flag;
    UINT32 type;
    UINT32 col_type;
    UINT16 *number;
};

struct SHEET_INFO
{
    SHEET sheet[MAX_SHEET];  // 图层主体
    VOID *temp_buffer;  
    UINT32 scrx, scry;  // 一个图层的 横，纵坐标
    UINT32 sheet_num;  //
    const FrameBufferConfig *fbc;
};

typedef struct
{
    UINT8 r;
    UINT8 g;
    UINT8 b;
    UINT8 a;    // 在TempBuffer里，这个没用
} SHEET_BUFFER;


#endif
