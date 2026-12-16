#include "editor_mail_internal.h"
#include "mail_crypto.h"
#include <string.h>

static Str sign_in_error(const EditorMailOAuthJob *job) {
    const char *label = str_cstr(&job->provider.label), *raw = str_cstr(&job->error);
    if (strstr(raw, "invalid_client") || strstr(raw, "unauthorized_client")) {
        Str dir = mail_data_dir();
        Str text = str_printf("%s did not accept the client ID/secret -- re-import the client (:MailSetup google "
                              "<client_secret JSON>) or check them in %s/oauth_clients.json",
                              label, str_cstr(&dir));
        str_free(&dir);
        return text;
    }
    if (strstr(raw, "redirect_uri_mismatch"))
        return str_printf("%s refused mep's return address -- the client must be a \"Desktop app\" client", label);
    if (strstr(raw, "access_denied") || strstr(raw, "cancelled in the browser"))
        return str_from_cstr("access was not granted -- if Google said \"access blocked\", add your address as a test "
                             "user (Google Auth Platform > Audience > Test users), or publish the app");
    if (strstr(raw, "admin_policy_enforced") || strstr(raw, "org_internal"))
        return str_from_cstr("your organisation's Google admin does not allow this app");
    if (strstr(raw, "mail access not granted"))
        return str_printf("%s signed you in but did not give mep your mail -- on the consent page, tick the box "
                          "\"Read, compose, send, and permanently delete all your email from Gmail\" (or \"Select "
                          "all\") before clicking Continue. Run :MailSignIn to try again",
                          label);
    if (strstr(raw, "signed in, but the mail server refused") && strstr(raw, "AUTHENTICATIONFAILED"))
        return str_printf(
            "%s -- if the consent page had checkboxes, the Gmail one must be ticked; run :MailSignIn to try again",
            raw);
    if (strstr(raw, "timed out"))
        return str_from_cstr("no answer from the browser within 5 minutes -- run :MailSignIn to try again");
    return str_from(str_view(&job->error));
}

static void account_ready(EditorState *e, const MailAccount *a, bool browser) {
    int id = mail_ui_workspace_buffer(e);
    if (id < 0) {
        ed_open_mail_in_place(e, str_view(&a->id));
        return;
    }
    MailSession *s = editor_mail_session_find(e, id);
    if (s && (browser || s->view == MAIL_VIEW_FOLDERS)) mail_ui_render(e, s);
}
static int oauth_run(MailWork *w, const MailCancel *cancel) {
    editor_mail_oauth_run(w->data, cancel);
    return 0;
}
static void oauth_done(MailWork *w, MailSession *s, int code) {
    (void)s;
    (void)code;
    EditorState *e = w->editor;
    EditorMailOAuthJob *job = w->data;
    if (!editor_mail_oauth_finish(e, job)) return;
    mail_ui_log("sign-in finished: %s", job->error.len ? str_cstr(&job->error) : "ok");
    if (job->error.len) {
        if (!sv_eq_cstr(str_view(&job->error), "cancelled")) {
            Str why = sign_in_error(job);
            mail_ui_notify(e, EDITOR_NOTIFY_ERROR, "Mail: %s", str_cstr(&why));
            mail_ui_status(e, "Mail sign-in failed: %s  (details: :MailLog)", str_cstr(&why));
            str_free(&why);
        }
        return;
    }
    size_t count = 0;
    if (!editor_mail_oauth_commit(e, job, &count))
        ed_notify(e, SV_LIT("Mail: could not write the accounts file"), EDITOR_NOTIFY_ERROR);
    if (job->warning.len) mail_ui_notify(e, EDITOR_NOTIFY_WARN, "Mail: %s", str_cstr(&job->warning));
    mail_ui_notify(e, EDITOR_NOTIFY_INFO, "Mail: signed in to %s (%zu folder%s)", str_cstr(&job->account.email), count,
                   count == 1 ? "" : "s");
    account_ready(e, &job->account, true);
}
static void start_browser(MailFlow *f) {
    EditorState *e = f->e;
    MailAccount *a = &f->setup->account;
    EditorMailJobResult *result = editor_mail_oauth_prepare(a);
    EditorMailOAuthJob *job = editor_mail_job_result_payload(result);
    if (!job->error.len && editor_mail_oauth_cancel(e)) mail_ui_log("restarting the browser sign-in");
    if (job->error.len || !editor_mail_oauth_listen(job)) {
        mail_ui_error(e, str_view(&job->error));
        editor_mail_job_result_unref(result);
        return;
    }
    const char *label = str_cstr(&job->provider.label);
    gfx_set_clipboard_text(str_cstr(&job->url), job->url.len);
    mail_ui_notify(e, EDITOR_NOTIFY_INFO,
                   "Mail: choose your %s account in the browser and click Allow (no browser? the address is on the "
                   "clipboard). If Google says \"access blocked\", add yourself as a test user -- :help mail.",
                   label);
    mail_ui_status(e, "Mail: waiting for the %s sign-in in your browser... (:MailSignIn restarts it)", label);
    mail_ui_log("starting %s sign-in%s%s", label, a->email.len ? " for " : "", str_cstr(&a->email));
    int id = mail_ui_spawn(mail_ui_work(e, NULL, -1, result), "mail: browser sign-in", oauth_run, oauth_done);
    editor_mail_oauth_track(e, job, id);
}
static void browser_sign_in(MailFlow *f) {
    MailAccount *a = &f->setup->account;
    StrView secret = str_view(&a->secret);
    if (!secret.len || sv_eq_cstr(secret, "command") || sv_eq_cstr(secret, "file")) editor_mail_choose_secret_store(a);
    mail_ui_secrets(f, sv_eq_cstr(str_view(&a->secret), "vault"), start_browser);
}
static bool import_client(EditorState *e, StrView input) {
    Str path = mail_ui_expand(input), text = {0}, error = {0};
    MailOAuthClient client = {0};
    bool ok = false;
    if (!fs_read_file(str_cstr(&path), &text))
        mail_ui_notify(e, EDITOR_NOTIFY_ERROR, "Mail: cannot read %s", str_cstr(&path));
    else if (!mail_parse_google_client_json(str_view(&text), &client, &error) ||
             !mail_save_oauth_client(SV_LIT("google"), &client, &error)) {
        mail_ui_error(e, str_view(&error));
        mail_ui_log("client import from %s failed: %s", str_cstr(&path), str_cstr(&error));
    } else {
        mail_ui_log("imported the Google client %s from %s", str_cstr(&client.id), str_cstr(&path));
        mail_ui_status(e, "Mail: Google client saved (%.12s...)", str_cstr(&client.id));
        ok = true;
    }
    mail_oauth_client_free(&client);
    mail_wipe(&text);
    str_free(&text);
    str_free(&path);
    str_free(&error);
    return ok;
}
static const MailOAuthProvider *provider(MailFlow *f) {
    return mail_oauth_provider_by_id(str_view(&f->setup->account.oauth_provider));
}
static void save_client(MailFlow *f, Str secret) {
    MailOAuthClient client = {str_from(str_view(&f->client)), secret};
    Str error = {0};
    StrView id = str_view(&f->setup->account.oauth_provider);
    if (mail_save_oauth_client(id, &client, &error)) {
        mail_ui_log("saved the %.*s client %s", (int)id.len, id.ptr, str_cstr(&client.id));
        browser_sign_in(f);
    } else
        mail_ui_error(f->e, str_view(&error));
    mail_oauth_client_free(&client);
    str_free(&error);
}
static void client_secret(void *ctx, StrView input) {
    MailFlow *f = ctx;
    Str secret = mail_clean_pasted_value(input);
    mail_wipe(&f->e->prompt_input_);
    if (!secret.len) {
        str_free(&secret);
        ed_notify(f->e, SV_LIT("Mail setup cancelled: no client secret"), EDITOR_NOTIFY_WARN);
        return;
    }
    save_client(f, secret);
}
static void ask_client_id(MailFlow *f);
static void client_id(void *ctx, StrView input) {
    MailFlow *f = ctx;
    const MailOAuthProvider *p = provider(f);
    str_free(&f->client);
    f->client = mail_clean_pasted_value(input);
    if (!f->client.len) {
        ed_notify(f->e, SV_LIT("Mail setup cancelled: no client ID"), EDITOR_NOTIFY_WARN);
        return;
    }
    if (sv_eq_cstr(str_view(&p->id), "google") && !mail_looks_like_google_client_id(str_view(&f->client))) {
        mail_ui_notify(
            f->e, EDITOR_NOTIFY_WARN,
            "Mail: \"%s\" does not look like a Google client ID (it ends in .apps.googleusercontent.com) -- try again",
            str_cstr(&f->client));
        ask_client_id(f);
        return;
    }
    if (!p->needs_secret) {
        save_client(f, (Str){0});
        return;
    }
    Str title = str_printf("%s client secret (from the same client)", str_cstr(&p->label));
    mail_ui_prompt(f, str_view(&title), SV_LIT(""), true, client_secret);
    str_free(&title);
}
static void ask_client_id(MailFlow *f) {
#ifdef __APPLE__
    const char *paste = "Cmd+V";
#else
    const char *paste = "Ctrl+V";
#endif
    Str title = str_printf("%s client ID (paste with %s; see :help mail)", str_cstr(&provider(f)->label), paste);
    mail_ui_prompt(f, str_view(&title), SV_LIT(""), false, client_id);
    str_free(&title);
}
static void use_found(void *ctx, bool yes) {
    MailFlow *f = ctx;
    if (!yes)
        ask_client_id(f);
    else if (import_client(f->e, str_view(&f->client)))
        browser_sign_in(f);
}
static void ask_client(MailFlow *f) {
    MailAccount *a = &f->setup->account;
    StrView id = str_view(&a->oauth_provider);
    if (!provider(f)) return;
    if (a->oauth_client_id.len || mail_have_oauth_client(id)) {
        browser_sign_in(f);
        return;
    }
    if (sv_eq_cstr(id, "google")) {
        str_free(&f->client);
        f->client = mail_find_google_client_json();
        if (f->client.len) {
            StrView file = path_basename(str_view(&f->client));
            Str q = str_printf("Use the Google client in %.*s (in Downloads)?", (int)file.len, file.ptr);
            mail_ui_confirm(f, str_view(&q), false, use_found);
            str_free(&q);
            return;
        }
    }
    ask_client_id(f);
}

static int setup_worker(MailWork *w, const MailCancel *cancel) {
    editor_mail_setup_probe(w->data, cancel);
    return 0;
}
static void setup_done(MailWork *w, MailSession *s, int code) {
    (void)s;
    (void)code;
    EditorState *e = w->editor;
    EditorMailSetup *st = w->data;
    mail_ui_log("password setup finished: %s%s%s%s", st->error.len ? str_cstr(&st->error) : "ok",
                st->stored ? "" : " (not saved: ", st->stored ? "" : str_cstr(&st->store_error), st->stored ? "" : ")");
    if (!st->stored)
        mail_ui_notify(e, EDITOR_NOTIFY_WARN, "Mail: the password was not saved (%s) -- it is kept until mep exits",
                       str_cstr(&st->store_error));
    size_t count = editor_mail_setup_complete(st, e);
    if (st->error.len) {
        mail_ui_notify(e, EDITOR_NOTIFY_ERROR, "Mail: %s: %s  (run :MailSetup again to fix it)",
                       str_cstr(&st->account.email), str_cstr(&st->error));
        return;
    }
    mail_ui_notify(e, EDITOR_NOTIFY_INFO, "Mail: %s is set up (%zu folder%s)", str_cstr(&st->account.email), count,
                   count == 1 ? "" : "s");
    account_ready(e, &st->account, false);
}
static void setup_ready(MailFlow *f) {
    EditorState *e = f->e;
    MailAccount *a = &f->setup->account;
    if (!editor_mail_setup_commit(f->setup, e))
        ed_notify(e, SV_LIT("Mail: could not write the accounts file"), EDITOR_NOTIFY_ERROR);
    mail_ui_notify(e, EDITOR_NOTIFY_INFO, "Mail: checking %s...", str_cstr(&a->email));
    mail_ui_log("password setup for %s (%s), saving to \"%s\"", str_cstr(&a->email), str_cstr(&a->imap_host),
                str_cstr(&a->secret));
    mail_ui_spawn(mail_ui_work(e, NULL, -1, editor_mail_job_result_ref(f->result)), "mail: setup", setup_worker,
                  setup_done);
}
static void password_entered(void *ctx, StrView input) {
    MailFlow *f = ctx;
    bool accepted = editor_mail_setup_password(f->setup, input);
    mail_wipe(&f->e->prompt_input_);
    if (!accepted) {
        ed_notify(f->e, SV_LIT("Mail setup cancelled: no password given"), EDITOR_NOTIFY_WARN);
        return;
    }
    mail_ui_secrets(f, editor_mail_setup_choose_store(f->setup), setup_ready);
}
static void name_entered(void *ctx, StrView input) {
    MailFlow *f = ctx;
    editor_mail_setup_name(f->setup, input);
    if (editor_mail_setup_name_step(f->setup, true) == EDITOR_MAIL_SETUP_PASSWORD) {
        Str title = editor_mail_setup_password_title(f->setup);
        mail_ui_prompt(f, str_view(&title), SV_LIT(""), true, password_entered);
        str_free(&title);
    } else
        ask_client(f);
}
static void ask_name(MailFlow *f) {
    if (editor_mail_setup_name_step(f->setup, false) == EDITOR_MAIL_SETUP_SIGN_IN) {
        browser_sign_in(f);
        return;
    }
    mail_ui_prompt(f, SV_LIT("Your name (shown as the sender)"), str_view(&f->setup->account.name), false,
                   name_entered);
}
static void method_chosen(void *ctx, bool yes) {
    MailFlow *f = ctx;
    const MailOAuthProvider *p = mail_oauth_provider_for_mail(str_view(&f->setup->account.provider));
    editor_mail_setup_method(f->setup, yes, str_view(&p->id));
    ask_name(f);
}
static void smtp_entered(void *ctx, StrView input) {
    MailFlow *f = ctx;
    editor_mail_setup_set_server(f->setup, input, true);
    ask_name(f);
}
static void imap_entered(void *ctx, StrView input) {
    MailFlow *f = ctx;
    editor_mail_setup_set_server(f->setup, input, false);
    Str server = editor_mail_setup_server_prompt(f->setup, true);
    mail_ui_prompt(f, SV_LIT("SMTP server (host or host:port; 465 = TLS, 587 = STARTTLS)"), str_view(&server), false,
                   smtp_entered);
    str_free(&server);
}
static void email_entered(void *ctx, StrView input) {
    MailFlow *f = ctx;
    Str email = {0};
    switch (editor_mail_setup_email(f->setup, f->e, input, f->google_ready, &email)) {
        case EDITOR_MAIL_SETUP_BROWSER:
            editor_mail_setup_provider(f->setup, SV_LIT("google"));
            ask_client(f);
            break;
        case EDITOR_MAIL_SETUP_INVALID:
            mail_ui_notify(f->e, EDITOR_NOTIFY_WARN, "Mail setup: \"%s\" is not an email address", str_cstr(&email));
            break;
        case EDITOR_MAIL_SETUP_PRESET:
            if (!mail_oauth_provider_for_mail(str_view(&f->setup->account.provider)))
                ask_name(f);
            else {
                Str q = str_printf("Sign in to %s in your browser? (No: type an app password here instead)",
                                   str_cstr(&f->setup->account.email));
                mail_ui_confirm(f, str_view(&q), false, method_chosen);
                str_free(&q);
            }
            break;
        case EDITOR_MAIL_SETUP_CUSTOM: {
            Str server = editor_mail_setup_server_prompt(f->setup, false);
            mail_ui_prompt(f, SV_LIT("IMAP server (host or host:port; 993 = TLS, 143 = STARTTLS)"), str_view(&server),
                           false, imap_entered);
            str_free(&server);
            break;
        }
    }
    str_free(&email);
}
static MailFlow *new_setup(EditorState *e) {
    MailFlow *f = mail_ui_flow(e);
    f->result = editor_mail_setup_new();
    f->setup = editor_mail_job_result_payload(f->result);
    return f;
}
void ed_mail_setup(EditorState *e, StrView args) {
    mail_ui_accounts(e);
    MailFlow *f = new_setup(e);
    Str path = {0};
    StrView id = editor_mail_setup_command(args, &path);
    if (id.len) {
        if (!path.len || import_client(e, str_view(&path))) {
            editor_mail_setup_provider(f->setup, id);
            ask_client(f);
        }
    } else {
        Str found = mail_find_google_client_json();
        f->google_ready = mail_have_oauth_client(SV_LIT("google")) || found.len;
        str_free(&found);
        mail_ui_prompt(
            f,
            f->google_ready
                ? SV_LIT("Email address to set up -- or leave it empty to sign in with Google in your browser")
                : SV_LIT("Email address to set up (Gmail, Outlook, iCloud, Yahoo, Fastmail... or any IMAP server)"),
            SV_LIT(""), false, email_entered);
    }
    str_free(&path);
    mail_ui_release(f);
}
void ed_mail_sign_in(EditorState *e, StrView args) {
    mail_ui_accounts(e);
    if (!editor_mail_account_count(e)) {
        ed_mail_setup(e, SV_LIT(""));
        return;
    }
    MailSession *s = editor_mail_session_find(e, ed_current_buffer_id(e));
    Str want = mail_lower(sv_trim(args));
    int index = want.len ? editor_mail_account_match(e, str_view(&want)) : s ? s->account : 0;
    str_free(&want);
    if (index < 0) {
        mail_ui_notify(e, EDITOR_NOTIFY_ERROR, "Mail: no account \"%.*s\"", (int)args.len, args.ptr);
        return;
    }
    MailFlow *f = new_setup(e);
    MailAccount *a = &f->setup->account;
    mail_account_copy(a, editor_mail_account_at(e, index));
    f->setup->browser = true;
    if (!a->oauth_provider.len) {
        const MailOAuthProvider *p = mail_oauth_provider_for_mail(str_view(&a->provider));
        if (!p) {
            mail_ui_notify(e, EDITOR_NOTIFY_WARN,
                           "Mail: browser sign-in is available for Gmail and Outlook accounts; %s signs in with a "
                           "password (:MailSetup)",
                           str_cstr(&a->email));
            mail_ui_release(f);
            return;
        }
        str_set(&a->oauth_provider, str_view(&p->id));
    }
    ask_client(f);
    mail_ui_release(f);
}
