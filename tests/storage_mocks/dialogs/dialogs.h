/* SPDX-License-Identifier: GPL-2.0-only */
#pragma once
#include <storage/storage.h>
typedef struct {
  int unused;
} DialogsApp;
typedef struct {
  const char *base_path;
  bool select_right;
  bool skip_assets;
  bool hide_dot_files;
} DialogsFileBrowserOptions;
void dialog_file_browser_set_basic_options(DialogsFileBrowserOptions *,
                                           const char *, void *);
bool dialog_file_browser_show(DialogsApp *, FuriString *, FuriString *,
                              const DialogsFileBrowserOptions *);

typedef struct {int unused;} DialogMessage;
typedef enum {DialogMessageButtonBack, DialogMessageButtonLeft, DialogMessageButtonCenter, DialogMessageButtonRight} DialogMessageButton;
enum {AlignCenter,AlignTop};
DialogMessage* dialog_message_alloc(void);
void dialog_message_free(DialogMessage*);
void dialog_message_set_header(DialogMessage*,const char*,int,int,int,int);
void dialog_message_set_text(DialogMessage*,const char*,int,int,int,int);
void dialog_message_set_buttons(DialogMessage*,const char*,const char*,const char*);
DialogMessageButton dialog_message_show(DialogsApp*,DialogMessage*);
