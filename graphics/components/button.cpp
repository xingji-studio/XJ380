#include <graphics/sheet.h>
#include <graphics/components/button.h>
#include <proto.hpp>
#include <ttf.h>
#include <syscall/syscall.h>

button_regt_p first_button;

static const SHEET_BUFFER kFlatButtonBg         = {0xf3, 0xf3, 0xf3, 0xff};
static const SHEET_BUFFER kFlatButtonBorder     = {0xc8, 0xc8, 0xc8, 0xff};
static const SHEET_BUFFER kFlatButtonAccent     = {0x00, 0x78, 0xd7, 0xff};
static const SHEET_BUFFER kFlatButtonAccentText = {0xff, 0xff, 0xff, 0xff};
static const SHEET_BUFFER kFlatButtonText       = {0x20, 0x20, 0x20, 0xff};

// X 和 Y 为相对位置
void register_button_components(SHEET *sheet, int x1, int y1, int x2, int y2, int CRLid)
{
    button_regt_p front_p = first_button;
    while (front_p != NULL)
    {
        if (front_p->obj_sheet == sheet && front_p->CRLid == CRLid)
        {
            front_p->x1 = x1;
            front_p->y1 = y1;
            front_p->x2 = x2;
            front_p->y2 = y2;
            return;
        }
        front_p = front_p->next;
    }

    button_regt_p new_button = (button_regt_p)malloc(sizeof(button_regt));
    new_button->obj_sheet = sheet;
    new_button->x1 = x1;
    new_button->y1 = y1;
    new_button->x2 = x2;
    new_button->y2 = y2;
    new_button->CRLid = CRLid;
    new_button->next = NULL;

    front_p = first_button;
    if (front_p != NULL)
    {
        while (true)
        {
            if (front_p->next == NULL)
            {
                // 仅需在末尾插入即可
                front_p->next = new_button;
                new_button->prev = front_p;
                break;
            }
            front_p = front_p->next;
        }
    }
    else
    {
        first_button = new_button;
        new_button->prev = NULL;
    }
}

void unregister_button_components(SHEET *sheet, int CRLid)
{
    button_regt_p front_p = first_button;
    while (true)
    {
        if (front_p == NULL)
        {
            break;
        }
        else if (front_p->obj_sheet == sheet && front_p->CRLid == CRLid)
        {
            button_regt_p next = front_p->next;
            if (front_p->prev != NULL) front_p->prev->next = front_p->next;
            if (front_p->next != NULL) front_p->next->prev = front_p->prev;
            if (front_p == first_button) first_button = next;
            free(front_p);
            front_p = next;
            continue;
        }
        front_p = front_p->next;
    }
}

void process_click_event(SHEET *current_sht, int x, int y)
{
    button_regt_p front_p = first_button;
    while (true)
    {
        if (front_p == NULL)
        {
            break;
        }
        else if (front_p->obj_sheet == current_sht)
        {
            WINDOWLSP current_window = sht_found_win(xwmii, sht_img, current_sht);
            if (x >= front_p->x1 && x <= front_p->x2 
             && y >= front_p->y1 && y <= front_p->y2)
            {
                if (current_window != NULL)
                {
                    do_message(MSG_CRL, front_p->CRLid, NULL, current_window->WinMPf, current_window->w_task);
                }
            }
        }
        front_p = front_p->next;
    }
}

void put_button_theme(WINDOWLS *windowls, int x, int y, char *str, int CRLid, bool underline)
{
    uint64_t width = calc_ttf_length(str, 10);
    draw_rect(sht_img, windowls->w_sheet, x, y, x + width + 21, y + 23,
              underline ? kFlatButtonAccent : kFlatButtonBg);
    draw_rect(sht_img, windowls->w_sheet, x, y, x + width + 21, y, underline ? kFlatButtonAccent : kFlatButtonBorder);
    draw_rect(sht_img, windowls->w_sheet, x, y + 23, x + width + 21, y + 23,
              underline ? kFlatButtonAccent : kFlatButtonBorder);
    draw_rect(sht_img, windowls->w_sheet, x, y, x, y + 23, underline ? kFlatButtonAccent : kFlatButtonBorder);
    draw_rect(sht_img, windowls->w_sheet, x + width + 21, y, x + width + 21, y + 23,
              underline ? kFlatButtonAccent : kFlatButtonBorder);
    register_button_components(found_sheet_byid(sht_img, windowls->w_sheet), 
                               x, y, x + width + 22, y + 24, CRLid);

    if (!underline) { print_box_ttf(sht_img, windowls->w_sheet, str, kFlatButtonText, x + 12, y + 4, 10); }
    else { print_box_ttf(sht_img, windowls->w_sheet, str, kFlatButtonAccentText, x + 12, y + 4, 10); }
}
