#ifndef MEP_MAIL_UI_H
#define MEP_MAIL_UI_H

// State behind the :Mail pane (editor_mail.cpp). The pane is an ordinary,
// read-only text buffer whose lines are regenerated from this state, so
// every Vim motion, search, count and mark works on it unchanged; the
// mail commands are single keys layered on top (MailUi::HandleKey).
//
// One mail buffer per workspace, navigated like a file manager:
//
//   Folders  --Enter-->  List  --Enter-->  Message
//            <---- h/- ---     <---- q/- ---
//
// Compose buffers are separate: real draft files under
// MailDataDir()/drafts, edited as plain text and sent with :MailSend.

#include "mail_ui_core.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef MailSessionCore MailSession;

#ifdef __cplusplus
}
#endif

#endif  // MEP_MAIL_UI_H
