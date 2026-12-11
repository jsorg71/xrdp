
/**
 * xrdp: A Remote Desktop Protocol server.
 *
 * Copyright (C) Jay Sorg 2026
 *
 * Licensed under the Apache License, Version 2.0 (the "License");
 * you may not use this file except in compliance with the License.
 * You may obtain a copy of the License at
 *
 *     http://www.apache.org/licenses/LICENSE-2.0
 *
 * Unless required by applicable law or agreed to in writing, software
 * distributed under the License is distributed on an "AS IS" BASIS,
 * WITHOUT WARRANTIES OR CONDITIONS OF ANY KIND, either express or implied.
 * See the License for the specific language governing permissions and
 * limitations under the License.
 *
 * prompt dialog
 */

#if defined(HAVE_CONFIG_H)
#include <config_ac.h>
#endif

#include "xrdp.h"
#include "explicit_bzero.h"
#include "scp.h"
#include "string_calls.h"
#include "xrdp_login_lvgl.h"

#define PROMPT_OK    1
#define PROMPT_CANCEL 2
#define PROMPT_EDIT  3
#define PROMPT_BACK  4

#define EDIT_CAPACITY 256
#define PROMPT_MARGIN 15
#define PROMPT_TEXT_TOP 30

/*****************************************************************************/
static void
prompt_show_page(struct xrdp_bitmap *wnd)
{
    const int page_size = wnd->wm->prompt_page_size;
    struct xrdp_bitmap *ok = xrdp_bitmap_get_child_by_id(wnd, PROMPT_OK);
    const int more = wnd->item_index + page_size < wnd->string_list->count;

    set_string(&ok->caption1, more ? "Next" :
               wnd->wm->prompt_kind == XRDP_PROMPT_BANNER ? "Accept" : "OK");
    xrdp_bitmap_invalidate(wnd, 0);
}

/*****************************************************************************/
static int
prompt_line_height(const struct xrdp_wm *wm, struct xrdp_painter *p)
{
    return MAX(1, MAX(wm->xrdp_config->cfg_globals.ls_scaled.edit_height,
                      (int)xrdp_painter_font_body_height(p)));
}

/*****************************************************************************/
static void
prompt_paint_text(struct xrdp_bitmap *wnd, struct xrdp_painter *p)
{
    const int line_height = prompt_line_height(wnd->wm, p);
    const int last = MIN(wnd->item_index + wnd->wm->prompt_page_size,
                         wnd->string_list->count);
    int y = PROMPT_TEXT_TOP;
    /* Clear the text area in the same update as the new page. Rows on a
     * shorter page must be erased even when they have no replacement text. */
    p->fg_color = wnd->bg_color;
    xrdp_painter_fill_rect(p, wnd, PROMPT_MARGIN, y,
                           wnd->width - 2 * PROMPT_MARGIN,
                           wnd->wm->prompt_page_size * line_height);
    p->fg_color = wnd->wm->black;
    for (int i = wnd->item_index; i < last; ++i, y += line_height)
    {
        const char *line = (const char *)list_get_item(wnd->string_list, i);
        xrdp_painter_draw_text(p, wnd, PROMPT_MARGIN, y, line);
    }
}

/*****************************************************************************/
void
xrdp_prompt_close(struct xrdp_wm *wm)
{
    struct xrdp_bitmap *wnd = wm->prompt_wnd;
    wm->prompt_waiting_for_reply = 0;
    if (wnd != NULL)
    {
        struct xrdp_bitmap *edit = xrdp_bitmap_get_child_by_id(wnd, PROMPT_EDIT);
        if (edit != NULL)
        {
            explicit_bzero(edit->caption1, EDIT_CAPACITY);
        }
        xrdp_bitmap_delete(wnd);
    }
}

/*****************************************************************************/
static int
prompt_notify(struct xrdp_bitmap *wnd, struct xrdp_bitmap *sender,
              int msg, long param1, long param2)
{
    if (msg == WM_PAINT)
    {
        prompt_paint_text(wnd, (struct xrdp_painter *)param1);
        return 0;
    }
    if (msg != 1 || sender == NULL)
    {
        return 0;
    }

    struct xrdp_wm *wm = wnd->wm;
    const int page_size = wm->prompt_page_size;
    if (!wm->prompt_waiting_for_reply)
    {
        return 0;
    }
    if (sender->id == PROMPT_BACK)
    {
        if (wnd->item_index > 0)
        {
            wnd->item_index -= page_size;
            prompt_show_page(wnd);
        }
        return 0;
    }
    if (sender->id == PROMPT_OK &&
            wnd->item_index + page_size < wnd->string_list->count)
    {
        wnd->item_index += page_size;
        prompt_show_page(wnd);
        return 0;
    }
    if (sender->id != PROMPT_OK && sender->id != PROMPT_CANCEL)
    {
        return 0;
    }

    wm->prompt_waiting_for_reply = 0;
    if (wm->prompt_kind == XRDP_PROMPT_BANNER)
    {
        if (sender->id == PROMPT_OK)
        {
            wm->login_banner_accepted = 1;
            xrdp_wm_set_login_state(wm, WMLS_RESET);
        }
        else
        {
            g_set_wait_obj(wm->pro_layer->self_term_event);
        }
        return 0;
    }

    struct xrdp_bitmap *edit = xrdp_bitmap_get_child_by_id(wnd, PROMPT_EDIT);
    int error;
    if (sender->id == PROMPT_CANCEL)
    {
        error = scp_send_prompt_cancel(wm->mm->sesman_trans);
    }
    else if (edit != NULL)
    {
        error = scp_send_prompt_response(wm->mm->sesman_trans, edit->caption1);
    }
    else
    {
        error = scp_send_prompt_ack(wm->mm->sesman_trans);
    }
    if (edit != NULL)
    {
        explicit_bzero(edit->caption1, EDIT_CAPACITY);
        edit->edit_pos = 0;
        xrdp_bitmap_invalidate(edit, 0);
    }

    if (error != 0)
    {
        wm->mm->mmcs_expecting_msg = 0;
        wm->mm->delete_sesman_trans = 1;
        xrdp_wm_log_msg(wm, LOG_LEVEL_ERROR, "Could not reply to PAM prompt");
        xrdp_wm_mod_connect_done(wm, 1);
    }
    return 0;
}

/*****************************************************************************/
static struct xrdp_bitmap *
prompt_control(struct xrdp_bitmap *wnd, int type, int id,
               int x, int y, int width, int height)
{
    struct xrdp_bitmap *control = xrdp_bitmap_create(width, height, wnd->bpp,
                                  type, wnd->wm);
    if (control != NULL)
    {
        list_add_item(wnd->child_list, (intptr_t)control);
        control->parent = wnd;
        control->owner = wnd;
        control->left = x;
        control->top = y;
        control->id = id;
        control->tab_stop = 1;
    }
    return control;
}

/*****************************************************************************/
static int
append_line(struct list *lines, const char *line)
{
    char *copy = g_strdup(line);
    if (copy == NULL)
    {
        return 1;
    }
    list_add_item(lines, (intptr_t)copy);
    return 0;
}

/*****************************************************************************/
/* Wrap by displayed width. The byte limit also bounds the painter's line
 * buffer. Keep explicit newlines and never split a UTF-8 character. */
static int
wrap_text(struct list *lines, struct xrdp_painter *p, const char *text, int width)
{
    char line[256];
    int len = 0;
    int space = -1;
    const char *after_space = NULL;

    while (*text != '\0')
    {
        const char *next = text;
        char32_t ch = utf8_get_next_char(&next, NULL);
        if (ch == '\r' && *next == '\n')
        {
            text = next;
            continue;
        }
        if (ch == '\n' || ch == '\r')
        {
            line[len] = '\0';
            if (append_line(lines, line) != 0)
            {
                return 1;
            }
            len = 0;
            space = -1;
            text = next;
            continue;
        }
        if (ch < 0x20 || ch == 0x7f)
        {
            ch = ' ';
        }

        int bytes = utf_char32_to_utf8(ch, line + len);
        if (bytes <= 0)
        {
            return 1;
        }
        line[len + bytes] = '\0';
        if (len + bytes >= (int)sizeof(line) - 5 ||
                xrdp_painter_text_width(p, line) > width)
        {
            if (len == 0)
            {
                return 1; /* A single glyph cannot fit in this viewport. */
            }
            if (space > 0)
            {
                len = space;
                text = after_space;
            }
            else if (ch == ' ')
            {
                text = next;
            }
            line[len] = '\0';
            if (append_line(lines, line) != 0)
            {
                return 1;
            }
            len = 0;
            space = -1;
        }
        else
        {
            if (ch == ' ')
            {
                space = len;
                after_space = next;
            }
            len += bytes;
            text = next;
        }
    }
    line[len] = '\0';
    return len > 0 || lines->count == 0 ? append_line(lines, line) : 0;
}

/*****************************************************************************/
int
xrdp_prompt_show(struct xrdp_wm *wm, enum xrdp_prompt_kind kind,
                 const char *title, const char *text)
{
    const struct xrdp_ls_dimensions *cfg = &wm->xrdp_config->cfg_globals.ls_scaled;
    const int input = kind == XRDP_PROMPT_INPUT || kind == XRDP_PROMPT_PASSWORD;
    const int margin = PROMPT_MARGIN;
    const int width = MIN(cfg->prompt_wnd_width, wm->screen->width);
    const int height = MIN(cfg->prompt_wnd_height, wm->screen->height);
    const int content_width = width - 2 * margin;
    const int button_y = height - margin - cfg->default_btn_height;
    const int edit_y = button_y - margin - cfg->edit_height;
    const int text_bottom = (input ? edit_y : button_y) - margin;
    struct xrdp_bitmap *wnd;
    struct xrdp_painter *p;
    struct xrdp_bitmap *ok;
    struct xrdp_bitmap *cancel;
    struct xrdp_bitmap *edit = NULL;
    int rv = 1;

    xrdp_prompt_close(wm);
    /* The bitmap prompt is shared by legacy and LVGL login flows. LVGL owns
     * the screen and input while it is active, so release it before showing it. */
    xrdp_login_lvgl_delete(wm);
    wnd = xrdp_bitmap_create(width, height, wm->screen->bpp, WND_TYPE_WND, wm);
    if (wnd == NULL)
    {
        return 1;
    }
    wnd->string_list = list_create();
    wnd->string_list->auto_free = 1;
    wnd->owner = wm->screen;
    wnd->bg_color = wm->grey;
    wnd->left = (wm->screen->width - width) / 2;
    wnd->top = (wm->screen->height - height) / 2;
    wnd->notify = prompt_notify;
    set_string(&wnd->caption1, title);
    p = xrdp_painter_create(wm, wm->session);
    xrdp_painter_font_needed(p);
    const int line_height = prompt_line_height(wm, p);
    const int page_size = (text_bottom - PROMPT_TEXT_TOP) / line_height;
    const int button_width = MAX(xrdp_painter_text_width(p, "Cancel"),
                                 xrdp_painter_text_width(p, "Accept")) +
                             DEFAULT_BUTTON_MARGIN_W;
    const int right = width - margin - button_width;
    if (page_size <= 0 || content_width < 3 * button_width + 2 * margin ||
            wrap_text(wnd->string_list, p, text, content_width) != 0)
    {
        goto done;
    }

    ok = prompt_control(wnd, WND_TYPE_BUTTON, PROMPT_OK, right - button_width - margin,
                        button_y, button_width, cfg->default_btn_height);
    cancel = prompt_control(wnd, WND_TYPE_BUTTON, PROMPT_CANCEL, right, button_y,
                            button_width, cfg->default_btn_height);
    if (ok == NULL || cancel == NULL)
    {
        goto done;
    }
    set_string(&cancel->caption1, "Cancel");
    if (wnd->string_list->count > page_size)
    {
        struct xrdp_bitmap *back = prompt_control(wnd, WND_TYPE_BUTTON, PROMPT_BACK,
                                   margin, button_y, button_width,
                                   cfg->default_btn_height);
        if (back == NULL)
        {
            goto done;
        }
        set_string(&back->caption1, "Back");
    }
    if (input)
    {
        edit = prompt_control(wnd, WND_TYPE_EDIT, PROMPT_EDIT, margin,
                              edit_y, content_width, cfg->edit_height);
        if (edit == NULL || (edit->caption1 = (char *)g_malloc(EDIT_CAPACITY, 1)) == NULL)
        {
            goto done;
        }
        edit->pointer = 1; /* I-beam */
        edit->password_char = kind == XRDP_PROMPT_PASSWORD ? '*' : 0;
    }
    wnd->default_button = ok;
    wnd->esc_button = cancel;
    wnd->focused_control = input ? edit : ok;
    wm->prompt_kind = kind;
    wm->prompt_page_size = page_size;
    wm->prompt_waiting_for_reply = 1;
    wm->prompt_wnd = wnd;
    wnd->parent = wm->screen;
    list_insert_item(wm->screen->child_list, 0, (intptr_t)wnd);
    xrdp_wm_set_focused(wm, wnd);
    prompt_show_page(wnd);
    xrdp_bitmap_invalidate(wm->screen, NULL);
    rv = 0;

done:
    xrdp_painter_delete(p);
    if (rv != 0)
    {
        xrdp_bitmap_delete(wnd);
    }
    return rv;
}
