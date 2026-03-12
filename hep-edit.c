/*
 * hep-edit — a VSCode-style editor for the hep ecosystem
 *
 * build:  make
 * run:    ./hep-edit [directory]
 *
 * depends: libgtk-3-dev libvte-2.91-dev
 *   sudo apt install libgtk-3-dev libvte-2.91-dev
 *
 * layout:
 *   ┌──────────────────────────────────────────────────────┐
 *   │ menubar                                              │
 *   ├──────────────┬───────────────────────────────────────┤
 *   │              │  [tab1] [tab2] ...                    │
 *   │  file tree   │──────────────────────────────────────-│
 *   │  sidebar     │  editor area (GtkTextView)            │
 *   │              │                                       │
 *   │              ├───────────────────────────────────────┤
 *   │              │  hep panel (diff/log/commit)          │
 *   ├──────────────┴───────────────────────────────────────┤
 *   │ [branch: main] [M:2] [✓] status bar         Ln Col  │
 *   └──────────────────────────────────────────────────────┘
 */

#include <gtk/gtk.h>
#include <vte/vte.h>
#include <gdk/gdkkeysyms.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <dirent.h>
#include <libgen.h>
#include <errno.h>
#include <fcntl.h>

/* ── constants ──────────────────────────────────────────────────────────── */

#define APP_NAME     "hep-edit"
#define APP_VERSION  "1.0.0"
#define MAX_TABS     32
#define MAX_PATH     4096
#define MAX_CMD      8192

/* dark theme colours matching hep's web UI */
#define COL_BG          "#0d1117"
#define COL_BG2         "#161b22"
#define COL_BORDER      "#30363d"
#define COL_FG          "#c9d1d9"
#define COL_FG_DIM      "#8b949e"
#define COL_ACCENT      "#58a6ff"
#define COL_GREEN       "#3fb950"
#define COL_RED         "#f85149"
#define COL_YELLOW      "#d29922"
#define COL_PURPLE      "#8957e5"
#define COL_ORANGE      "#f78166"

/* syntax highlight tag names */
#define TAG_KEYWORD     "kw"
#define TAG_STRING      "str"
#define TAG_COMMENT     "cmt"
#define TAG_NUMBER      "num"
#define TAG_PREPROC     "pp"
#define TAG_TYPE        "ty"
#define TAG_FUNCTION    "fn"

/* ── data types ─────────────────────────────────────────────────────────── */

typedef struct {
    char       path[MAX_PATH];   /* full path, empty = untitled */
    char       display[256];     /* filename shown in tab */
    GtkWidget *view;             /* GtkTextView */
    GtkWidget *scroll;           /* GtkScrolledWindow containing view */
    gboolean   modified;
    gboolean   is_new;
} Tab;

typedef struct {
    /* main window */
    GtkWidget *window;
    GtkWidget *paned_h;       /* horizontal: sidebar | editor+panel */
    GtkWidget *paned_v;       /* vertical:   editor  | terminal     */
    GtkWidget *paned_edit;    /* vertical:   tabs    | hep panel    */

    /* sidebar */
    GtkWidget *tree_view;
    GtkWidget *tree_scroll;
    GtkTreeStore *tree_store;

    /* editor */
    GtkWidget *notebook;

    /* hep panel */
    GtkWidget *hep_view;       /* GtkTextView — hep output */
    GtkWidget *hep_scroll;
    GtkWidget *hep_entry;      /* command entry */
    GtkWidget *hep_toolbar;    /* quick buttons */

    /* terminal (VTE) */
    GtkWidget *terminal;
    GtkWidget *term_scroll;

    /* status bar */
    GtkWidget *statusbar;
    GtkWidget *lbl_branch;
    GtkWidget *lbl_modified;
    GtkWidget *lbl_position;
    GtkWidget *lbl_filetype;

    /* state */
    Tab        tabs[MAX_TABS];
    int        ntabs;
    int        active_tab;
    char       root_dir[MAX_PATH];
    char       hep_branch[256];
    int        hep_modified_count;
    gboolean   hep_available;
} App;

static App app;

/* ── forward declarations ───────────────────────────────────────────────── */
static void editor_open_file(const char *path);
static void editor_new_tab(void);
static void hep_run(const char *cmd, gboolean clear);
static void status_update(void);
static void tree_populate(const char *dir);
static Tab *active_tab(void);
static void syntax_highlight(Tab *tab);

/* ── utilities ──────────────────────────────────────────────────────────── */

static void gdk_rgba_from_hex(GdkRGBA *c, const char *hex) {
    gdk_rgba_parse(c, hex);
}

static gboolean file_exists(const char *p) {
    struct stat st;
    return stat(p, &st) == 0;
}

static gboolean is_directory(const char *p) {
    struct stat st;
    return stat(p, &st) == 0 && S_ISDIR(st.st_mode);
}

/* find the .hep root starting from dir, walking up */
static gboolean find_hep_root(const char *start, char *out) {
    char cur[MAX_PATH];
    snprintf(cur, sizeof(cur), "%s", start);
    for (int i = 0; i < 20; i++) {
        char hep[MAX_PATH];
        snprintf(hep, sizeof(hep), "%s/.hep", cur);
        if (file_exists(hep)) { snprintf(out, MAX_PATH, "%s", cur); return TRUE; }
        char parent[MAX_PATH];
        snprintf(parent, sizeof(parent), "%s/..", cur);
        char *rp = realpath(parent, NULL);
        if (!rp || strcmp(rp, cur) == 0) { free(rp); break; }
        snprintf(cur, sizeof(cur), "%s", rp);
        free(rp);
    }
    return FALSE;
}

/* run a command in root_dir, return output as newly allocated string */
static char *run_capture(const char *cmd) {
    char full[MAX_CMD];
    snprintf(full, sizeof(full), "cd %s && %s 2>&1", app.root_dir, cmd);
    FILE *f = popen(full, "r");
    if (!f) return strdup("(error)");
    GString *buf = g_string_new(NULL);
    char tmp[512];
    while (fgets(tmp, sizeof(tmp), f))
        g_string_append(buf, tmp);
    pclose(f);
    char *out = strdup(buf->str);
    g_string_free(buf, TRUE);
    return out;
}

/* get current branch name */
static void hep_refresh_status(void) {
    if (!app.hep_available) return;

    char hep_dir[MAX_PATH];
    if (!find_hep_root(app.root_dir, hep_dir)) return;

    /* read HEAD */
    char head_path[MAX_PATH];
    snprintf(head_path, sizeof(head_path), "%s/.hep/HEAD", hep_dir);
    FILE *f = fopen(head_path, "r");
    if (f) {
        char line[256]; fgets(line, sizeof(line), f); fclose(f);
        line[strcspn(line, "\n")] = '\0';
        if (strncmp(line, "ref: refs/heads/", 16) == 0)
            snprintf(app.hep_branch, sizeof(app.hep_branch), "%s", line + 16);
        else
            snprintf(app.hep_branch, sizeof(app.hep_branch), "%.8s", line);
    }

    /* count modified */
    char *light = run_capture("hep light 2>/dev/null | grep -c '^M'");
    app.hep_modified_count = atoi(light);
    free(light);
}

/* ── CSS / theming ──────────────────────────────────────────────────────── */

static const char *GLOBAL_CSS =
"* { font-family: 'JetBrains Mono', 'Fira Code', 'Cascadia Code', monospace; }"
"window { background-color: " COL_BG "; }"
"notebook { background-color: " COL_BG "; }"
"notebook > header { background-color: " COL_BG2 "; border-bottom: 1px solid " COL_BORDER "; }"
"notebook > header > tabs > tab {"
"  background-color: " COL_BG2 ";"
"  color: " COL_FG_DIM ";"
"  padding: 4px 12px;"
"  border-right: 1px solid " COL_BORDER ";"
"  border-bottom: 2px solid transparent;"
"}"
"notebook > header > tabs > tab:checked {"
"  color: " COL_FG ";"
"  border-bottom: 2px solid " COL_ACCENT ";"
"  background-color: " COL_BG ";"
"}"
"textview { background-color: " COL_BG "; color: " COL_FG "; caret-color: " COL_FG "; }"
"textview text { background-color: " COL_BG "; color: " COL_FG "; }"
"textview text selection { background-color: #264f78; }"
".hep-panel textview { background-color: " COL_BG2 "; }"
".hep-panel textview text { background-color: " COL_BG2 "; color: " COL_FG "; }"
"treeview { background-color: " COL_BG2 "; color: " COL_FG "; }"
"treeview:selected { background-color: #1c2128; color: " COL_FG "; }"
"treeview row:hover { background-color: #21262d; }"
"scrolledwindow { background-color: " COL_BG "; }"
".statusbar { background-color: " COL_BG2 "; border-top: 1px solid " COL_BORDER "; padding: 2px 8px; }"
".statusbar label { color: " COL_FG_DIM "; font-size: 0.85em; padding: 0 8px; }"
".branch-label { color: " COL_ACCENT "; }"
".modified-label { color: " COL_YELLOW "; }"
".hep-btn {"
"  background-color: " COL_BG2 ";"
"  color: " COL_FG ";"
"  border: 1px solid " COL_BORDER ";"
"  border-radius: 4px;"
"  padding: 3px 10px;"
"  font-size: 0.85em;"
"}"
".hep-btn:hover { background-color: #21262d; }"
"entry { background-color: " COL_BG2 "; color: " COL_FG "; border: 1px solid " COL_BORDER "; border-radius: 4px; padding: 4px 8px; }"
"entry:focus { border-color: " COL_ACCENT "; }"
"paned > separator { background-color: " COL_BORDER "; min-width: 1px; min-height: 1px; }"
".sidebar-header { background-color: " COL_BG2 "; color: " COL_FG_DIM "; padding: 4px 8px; font-size: 0.8em; letter-spacing: 0.1em; border-bottom: 1px solid " COL_BORDER "; }"
".tab-label-modified { color: " COL_YELLOW "; }"
"menubar { background-color: " COL_BG2 "; color: " COL_FG "; border-bottom: 1px solid " COL_BORDER "; }"
"menuitem { color: " COL_FG "; }"
"menuitem:hover { background-color: " COL_ACCENT "; }";

static void apply_css(void) {
    GtkCssProvider *prov = gtk_css_provider_new();
    gtk_css_provider_load_from_data(prov, GLOBAL_CSS, -1, NULL);
    gtk_style_context_add_provider_for_screen(
        gdk_screen_get_default(),
        GTK_STYLE_PROVIDER(prov),
        GTK_STYLE_PROVIDER_PRIORITY_APPLICATION);
    g_object_unref(prov);
}

/* ── syntax highlighting ────────────────────────────────────────────────── */

static const char *C_KEYWORDS[] = {
    "auto","break","case","char","const","continue","default","do","double",
    "else","enum","extern","float","for","goto","if","inline","int","long",
    "register","restrict","return","short","signed","sizeof","static","struct",
    "switch","typedef","union","unsigned","void","volatile","while",
    "#include","#define","#ifndef","#ifdef","#endif","#pragma","#if","#else",
    NULL
};
static const char *RUST_KEYWORDS[] = {
    "as","async","await","break","const","continue","crate","dyn","else","enum",
    "extern","false","fn","for","if","impl","in","let","loop","match","mod",
    "move","mut","pub","ref","return","self","Self","static","struct","super",
    "trait","true","type","unsafe","use","where","while","i8","i16","i32","i64",
    "i128","u8","u16","u32","u64","u128","f32","f64","usize","isize","bool",
    "String","Vec","Option","Result","Some","None","Ok","Err",
    NULL
};
static const char *PY_KEYWORDS[] = {
    "False","None","True","and","as","assert","async","await","break","class",
    "continue","def","del","elif","else","except","finally","for","from",
    "global","if","import","in","is","lambda","nonlocal","not","or","pass",
    "raise","return","try","while","with","yield",
    NULL
};

static void setup_tags(GtkTextBuffer *buf) {
    gtk_text_buffer_create_tag(buf, TAG_KEYWORD,  "foreground", COL_PURPLE,   "weight", PANGO_WEIGHT_BOLD, NULL);
    gtk_text_buffer_create_tag(buf, TAG_STRING,   "foreground", "#a5d6ff",    NULL);
    gtk_text_buffer_create_tag(buf, TAG_COMMENT,  "foreground", COL_FG_DIM,   "style", PANGO_STYLE_ITALIC, NULL);
    gtk_text_buffer_create_tag(buf, TAG_NUMBER,   "foreground", "#79c0ff",    NULL);
    gtk_text_buffer_create_tag(buf, TAG_PREPROC,  "foreground", COL_ORANGE,   NULL);
    gtk_text_buffer_create_tag(buf, TAG_TYPE,     "foreground", "#ffa657",    NULL);
    gtk_text_buffer_create_tag(buf, TAG_FUNCTION, "foreground", COL_YELLOW,   NULL);
}

static const char **keywords_for_file(const char *path) {
    if (!path || !*path) return C_KEYWORDS;
    const char *ext = strrchr(path, '.');
    if (!ext) return C_KEYWORDS;
    if (strcmp(ext, ".rs") == 0)  return RUST_KEYWORDS;
    if (strcmp(ext, ".py") == 0)  return PY_KEYWORDS;
    /* default C/C++/h */
    return C_KEYWORDS;
}

static gboolean is_word_char(char c) {
    return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') ||
           (c >= '0' && c <= '9') || c == '_' || c == '#';
}

static void highlight_range(GtkTextBuffer *buf, const char *text,
                             int offset, int len, const char **kws) {
    GtkTextIter start, end;

    /* clear all tags in range */
    gtk_text_buffer_get_iter_at_offset(buf, &start, offset);
    gtk_text_buffer_get_iter_at_offset(buf, &end,   offset + len);
    gtk_text_buffer_remove_all_tags(buf, &start, &end);

    /* walk character by character */
    int i = 0;
    while (i < len) {
        char c = text[i];

        /* line comment // */
        if (c == '/' && i+1 < len && text[i+1] == '/') {
            int start_i = i;
            while (i < len && text[i] != '\n') i++;
            GtkTextIter a, b;
            gtk_text_buffer_get_iter_at_offset(buf, &a, offset + start_i);
            gtk_text_buffer_get_iter_at_offset(buf, &b, offset + i);
            gtk_text_buffer_apply_tag_by_name(buf, TAG_COMMENT, &a, &b);
            continue;
        }
        /* block comment /* */
        if (c == '/' && i+1 < len && text[i+1] == '*') {
            int start_i = i; i += 2;
            while (i+1 < len && !(text[i] == '*' && text[i+1] == '/')) i++;
            i += 2;
            GtkTextIter a, b;
            gtk_text_buffer_get_iter_at_offset(buf, &a, offset + start_i);
            gtk_text_buffer_get_iter_at_offset(buf, &b, offset + i);
            gtk_text_buffer_apply_tag_by_name(buf, TAG_COMMENT, &a, &b);
            continue;
        }
        /* Python # comment */
        if (c == '#' && kws == PY_KEYWORDS) {
            int start_i = i;
            while (i < len && text[i] != '\n') i++;
            GtkTextIter a, b;
            gtk_text_buffer_get_iter_at_offset(buf, &a, offset + start_i);
            gtk_text_buffer_get_iter_at_offset(buf, &b, offset + i);
            gtk_text_buffer_apply_tag_by_name(buf, TAG_COMMENT, &a, &b);
            continue;
        }
        /* Rust // comment already covered above */

        /* string " or ' */
        if (c == '"' || c == '\'') {
            char q = c;
            int start_i = i; i++;
            while (i < len && text[i] != q) {
                if (text[i] == '\\') i++;
                i++;
            }
            i++; /* closing quote */
            GtkTextIter a, b;
            gtk_text_buffer_get_iter_at_offset(buf, &a, offset + start_i);
            gtk_text_buffer_get_iter_at_offset(buf, &b, offset + i);
            gtk_text_buffer_apply_tag_by_name(buf, TAG_STRING, &a, &b);
            continue;
        }

        /* number */
        if (c >= '0' && c <= '9') {
            int start_i = i;
            while (i < len && ((text[i] >= '0' && text[i] <= '9') ||
                   text[i]=='.' || text[i]=='x' || text[i]=='X' ||
                   (text[i]>='a' && text[i]<='f') ||
                   (text[i]>='A' && text[i]<='F') ||
                   text[i]=='u' || text[i]=='U' ||
                   text[i]=='l' || text[i]=='L')) i++;
            GtkTextIter a, b;
            gtk_text_buffer_get_iter_at_offset(buf, &a, offset + start_i);
            gtk_text_buffer_get_iter_at_offset(buf, &b, offset + i);
            gtk_text_buffer_apply_tag_by_name(buf, TAG_NUMBER, &a, &b);
            continue;
        }

        /* word (keyword check) */
        if (is_word_char(c) || c == '#') {
            int start_i = i;
            while (i < len && is_word_char(text[i])) i++;
            int wlen = i - start_i;
            /* check keyword */
            gboolean found = FALSE;
            for (int k = 0; kws[k]; k++) {
                if ((int)strlen(kws[k]) == wlen &&
                    strncmp(text + start_i, kws[k], wlen) == 0) {
                    GtkTextIter a, b;
                    gtk_text_buffer_get_iter_at_offset(buf, &a, offset + start_i);
                    gtk_text_buffer_get_iter_at_offset(buf, &b, offset + i);
                    const char *tag = (kws[k][0]=='#') ? TAG_PREPROC : TAG_KEYWORD;
                    gtk_text_buffer_apply_tag_by_name(buf, tag, &a, &b);
                    found = TRUE;
                    break;
                }
            }
            /* function call: word followed by '(' */
            if (!found && i < len && text[i] == '(') {
                GtkTextIter a, b;
                gtk_text_buffer_get_iter_at_offset(buf, &a, offset + start_i);
                gtk_text_buffer_get_iter_at_offset(buf, &b, offset + i);
                gtk_text_buffer_apply_tag_by_name(buf, TAG_FUNCTION, &a, &b);
            }
            continue;
        }

        i++;
    }
}

static void syntax_highlight(Tab *tab) {
    GtkTextBuffer *buf = gtk_text_view_get_buffer(GTK_TEXT_VIEW(tab->view));
    GtkTextIter start, end;
    gtk_text_buffer_get_start_iter(buf, &start);
    gtk_text_buffer_get_end_iter(buf, &end);
    gchar *text = gtk_text_buffer_get_text(buf, &start, &end, FALSE);
    highlight_range(buf, text, 0, strlen(text), keywords_for_file(tab->path));
    g_free(text);
}

/* throttled highlight: only re-highlight after a short pause */
static guint highlight_timer = 0;
static Tab  *highlight_pending_tab = NULL;

static gboolean highlight_timeout_cb(gpointer data) {
    Tab *tab = (Tab *)data;
    if (tab == highlight_pending_tab)
        syntax_highlight(tab);
    highlight_timer = 0;
    return G_SOURCE_REMOVE;
}

static void queue_highlight(Tab *tab) {
    if (highlight_timer) g_source_remove(highlight_timer);
    highlight_pending_tab = tab;
    highlight_timer = g_timeout_add(300, highlight_timeout_cb, tab);
}

/* ── file tree ──────────────────────────────────────────────────────────── */

enum { COL_ICON, COL_NAME, COL_FULL_PATH, COL_IS_DIR, N_COLS };

static GdkPixbuf *icon_for(const char *name, gboolean is_dir) {
    GtkIconTheme *theme = gtk_icon_theme_get_default();
    const char *icon_name;
    if (is_dir) {
        icon_name = "folder";
    } else {
        const char *ext = strrchr(name, '.');
        if (!ext) icon_name = "text-x-generic";
        else if (strcmp(ext,".c")==0||strcmp(ext,".h")==0) icon_name="text-x-csrc";
        else if (strcmp(ext,".rs")==0) icon_name="text-x-script";
        else if (strcmp(ext,".py")==0) icon_name="text-x-python";
        else if (strcmp(ext,".md")==0) icon_name="text-x-readme";
        else if (strcmp(ext,".toml")==0||strcmp(ext,".yml")==0||strcmp(ext,".yaml")==0)
            icon_name="text-x-generic";
        else icon_name="text-x-generic";
    }
    GdkPixbuf *pb = gtk_icon_theme_load_icon(theme, icon_name, 16,
                                             GTK_ICON_LOOKUP_USE_BUILTIN, NULL);
    if (!pb) pb = gtk_icon_theme_load_icon(theme, "text-x-generic", 16,
                                           GTK_ICON_LOOKUP_USE_BUILTIN, NULL);
    return pb;
}

/* compare: dirs before files, then alphabetical */
static int tree_sort_cmp(gconstpointer a, gconstpointer b) {
    int ad = GPOINTER_TO_INT(((GList*)a)->next->data);
    int bd = GPOINTER_TO_INT(((GList*)b)->next->data);
    if (ad && !bd) return -1;
    if (!ad && bd) return 1;
    return g_strcmp0(((GList*)a)->data, ((GList*)b)->data);
}

static void tree_populate_dir(GtkTreeStore *store, GtkTreeIter *parent,
                               const char *dir_path, int depth) {
    if (depth > 8) return;
    DIR *d = opendir(dir_path);
    if (!d) return;

    /* collect entries */
    GList *entries = NULL;
    struct dirent *de;
    while ((de = readdir(d))) {
        if (de->d_name[0] == '.') continue; /* skip hidden */
        char full[MAX_PATH];
        snprintf(full, sizeof(full), "%s/%s", dir_path, de->d_name);
        gboolean isdir = is_directory(full);
        GList *pair = NULL;
        pair = g_list_append(pair, g_strdup(de->d_name));
        pair = g_list_append(pair, GINT_TO_POINTER(isdir));
        pair = g_list_append(pair, g_strdup(full));
        entries = g_list_append(entries, pair);
    }
    closedir(d);

    /* sort */
    entries = g_list_sort(entries, tree_sort_cmp);

    for (GList *e = entries; e; e = e->next) {
        GList *pair = (GList*)e->data;
        char *name    = (char*)pair->data;
        gboolean isdir = GPOINTER_TO_INT(pair->next->data);
        char *full    = (char*)pair->next->next->data;

        GtkTreeIter iter;
        gtk_tree_store_append(store, &iter, parent);
        GdkPixbuf *icon = icon_for(name, isdir);
        gtk_tree_store_set(store, &iter,
            COL_ICON,      icon,
            COL_NAME,      name,
            COL_FULL_PATH, full,
            COL_IS_DIR,    isdir,
            -1);
        if (icon) g_object_unref(icon);

        if (isdir)
            tree_populate_dir(store, &iter, full, depth + 1);

        g_free(name); g_free(full);
        g_list_free(pair);
    }
    g_list_free(entries);
}

static void tree_populate(const char *dir) {
    gtk_tree_store_clear(app.tree_store);
    tree_populate_dir(app.tree_store, NULL, dir, 0);
    gtk_tree_view_expand_all(GTK_TREE_VIEW(app.tree_view));
}

static void tree_row_activated_cb(GtkTreeView *tv, GtkTreePath *path,
                                   GtkTreeViewColumn *col, gpointer data) {
    (void)col; (void)data;
    GtkTreeIter iter;
    gtk_tree_model_get_iter(GTK_TREE_MODEL(app.tree_store), &iter, path);
    gchar *full; gboolean isdir;
    gtk_tree_model_get(GTK_TREE_MODEL(app.tree_store), &iter,
                       COL_FULL_PATH, &full, COL_IS_DIR, &isdir, -1);
    if (!isdir) editor_open_file(full);
    g_free(full);
}

/* ── editor tabs ────────────────────────────────────────────────────────── */

static Tab *active_tab(void) {
    if (app.active_tab < 0 || app.active_tab >= app.ntabs) return NULL;
    return &app.tabs[app.active_tab];
}

static void tab_update_label(int idx) {
    if (idx < 0 || idx >= app.ntabs) return;
    Tab *t = &app.tabs[idx];
    GtkWidget *page = gtk_notebook_get_nth_page(GTK_NOTEBOOK(app.notebook), idx);
    if (!page) return;
    GtkWidget *lbl = gtk_notebook_get_tab_label(GTK_NOTEBOOK(app.notebook), page);
    if (!lbl) return;

    /* label is a box with a label + close button */
    GList *children = gtk_container_get_children(GTK_CONTAINER(lbl));
    if (children) {
        GtkWidget *text_lbl = GTK_WIDGET(children->data);
        char display[300];
        if (t->modified)
            snprintf(display, sizeof(display), "● %s", t->display);
        else
            snprintf(display, sizeof(display), "%s", t->display);
        gtk_label_set_text(GTK_LABEL(text_lbl), display);
        GtkStyleContext *sc = gtk_widget_get_style_context(text_lbl);
        if (t->modified)
            gtk_style_context_add_class(sc, "tab-label-modified");
        else
            gtk_style_context_remove_class(sc, "tab-label-modified");
        g_list_free(children);
    }
}

static void tab_close_clicked_cb(GtkButton *btn, gpointer data) {
    int idx = GPOINTER_TO_INT(data);
    if (idx < 0 || idx >= app.ntabs) return;
    Tab *t = &app.tabs[idx];

    if (t->modified) {
        GtkWidget *dlg = gtk_message_dialog_new(
            GTK_WINDOW(app.window),
            GTK_DIALOG_MODAL,
            GTK_MESSAGE_QUESTION,
            GTK_BUTTONS_YES_NO,
            "Save changes to '%s' before closing?", t->display);
        int resp = gtk_dialog_run(GTK_DIALOG(dlg));
        gtk_widget_destroy(dlg);
        if (resp == GTK_RESPONSE_YES) {
            /* save */
            if (t->path[0]) {
                GtkTextBuffer *buf = gtk_text_view_get_buffer(GTK_TEXT_VIEW(t->view));
                GtkTextIter s, e;
                gtk_text_buffer_get_start_iter(buf, &s);
                gtk_text_buffer_get_end_iter(buf, &e);
                gchar *text = gtk_text_buffer_get_text(buf, &s, &e, FALSE);
                g_file_set_contents(t->path, text, -1, NULL);
                g_free(text);
            }
        }
    }

    gtk_notebook_remove_page(GTK_NOTEBOOK(app.notebook), idx);
    /* shift tabs down */
    for (int i = idx; i < app.ntabs - 1; i++)
        app.tabs[i] = app.tabs[i+1];
    app.ntabs--;
    if (app.ntabs == 0) app.active_tab = -1;
    else app.active_tab = MIN(idx, app.ntabs - 1);
    status_update();
}

static void text_changed_cb(GtkTextBuffer *buf, gpointer data) {
    Tab *tab = (Tab *)data;
    tab->modified = TRUE;
    int idx = (int)(tab - app.tabs);
    tab_update_label(idx);
    queue_highlight(tab);
    status_update();
}

static void cursor_moved_cb(GtkTextBuffer *buf, GtkTextIter *loc,
                             GtkTextMark *mark, gpointer data) {
    (void)data;
    if (!gtk_text_mark_get_name(mark) ||
        strcmp(gtk_text_mark_get_name(mark), "insert") != 0) return;
    int line = gtk_text_iter_get_line(loc) + 1;
    int col  = gtk_text_iter_get_line_offset(loc) + 1;
    char pos[64];
    snprintf(pos, sizeof(pos), "Ln %d, Col %d", line, col);
    gtk_label_set_text(GTK_LABEL(app.lbl_position), pos);
}

static void editor_new_tab(void) {
    if (app.ntabs >= MAX_TABS) return;
    Tab *t = &app.tabs[app.ntabs];
    memset(t, 0, sizeof(Tab));
    t->is_new = TRUE;
    snprintf(t->display, sizeof(t->display), "untitled");

    /* text view */
    t->view = gtk_text_view_new();
    gtk_text_view_set_monospace(GTK_TEXT_VIEW(t->view), TRUE);
    gtk_text_view_set_left_margin(GTK_TEXT_VIEW(t->view), 12);
    gtk_text_view_set_right_margin(GTK_TEXT_VIEW(t->view), 12);
    gtk_text_view_set_top_margin(GTK_TEXT_VIEW(t->view), 8);
    gtk_text_view_set_wrap_mode(GTK_TEXT_VIEW(t->view), GTK_WRAP_NONE);

    GtkTextBuffer *buf = gtk_text_view_get_buffer(GTK_TEXT_VIEW(t->view));
    setup_tags(buf);
    g_signal_connect(buf, "changed",              G_CALLBACK(text_changed_cb),  t);
    g_signal_connect(buf, "mark-set",             G_CALLBACK(cursor_moved_cb),  NULL);

    /* scrolled window */
    t->scroll = gtk_scrolled_window_new(NULL, NULL);
    gtk_scrolled_window_set_policy(GTK_SCROLLED_WINDOW(t->scroll),
                                   GTK_POLICY_AUTOMATIC, GTK_POLICY_AUTOMATIC);
    gtk_container_add(GTK_CONTAINER(t->scroll), t->view);

    /* tab label: name + close button */
    GtkWidget *tab_box  = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 4);
    GtkWidget *tab_lbl  = gtk_label_new(t->display);
    GtkWidget *tab_close = gtk_button_new();
    GtkWidget *close_icon = gtk_image_new_from_icon_name("window-close-symbolic", GTK_ICON_SIZE_MENU);
    gtk_button_set_image(GTK_BUTTON(tab_close), close_icon);
    gtk_button_set_relief(GTK_BUTTON(tab_close), GTK_RELIEF_NONE);
    gtk_widget_set_name(tab_close, "tab-close");
    gtk_box_pack_start(GTK_BOX(tab_box), tab_lbl,   FALSE, FALSE, 0);
    gtk_box_pack_start(GTK_BOX(tab_box), tab_close, FALSE, FALSE, 0);
    gtk_widget_show_all(tab_box);

    int page = gtk_notebook_append_page(GTK_NOTEBOOK(app.notebook),
                                        t->scroll, tab_box);
    g_signal_connect(tab_close, "clicked", G_CALLBACK(tab_close_clicked_cb),
                     GINT_TO_POINTER(page));

    gtk_widget_show_all(t->scroll);
    gtk_notebook_set_current_page(GTK_NOTEBOOK(app.notebook), page);
    app.active_tab = app.ntabs;
    app.ntabs++;
    gtk_widget_grab_focus(t->view);
    status_update();
}

static void editor_open_file(const char *path) {
    /* check if already open */
    for (int i = 0; i < app.ntabs; i++) {
        if (strcmp(app.tabs[i].path, path) == 0) {
            gtk_notebook_set_current_page(GTK_NOTEBOOK(app.notebook), i);
            app.active_tab = i;
            return;
        }
    }

    if (app.ntabs >= MAX_TABS) return;

    /* read file */
    gchar *contents = NULL;
    gsize length = 0;
    GError *err = NULL;
    if (!g_file_get_contents(path, &contents, &length, &err)) {
        g_error_free(err);
        return;
    }

    /* create tab */
    editor_new_tab();
    Tab *t = &app.tabs[app.active_tab];
    snprintf(t->path, sizeof(t->path), "%s", path);
    char *base = g_path_get_basename(path);
    snprintf(t->display, sizeof(t->display), "%s", base);
    g_free(base);
    t->is_new   = FALSE;
    t->modified = FALSE;

    /* set text (block change signal) */
    GtkTextBuffer *buf = gtk_text_view_get_buffer(GTK_TEXT_VIEW(t->view));
    g_signal_handlers_block_by_func(buf, text_changed_cb, t);
    gtk_text_buffer_set_text(buf, contents, (gint)length);
    g_signal_handlers_unblock_by_func(buf, text_changed_cb, t);
    g_free(contents);

    /* move cursor to start */
    GtkTextIter iter;
    gtk_text_buffer_get_start_iter(buf, &iter);
    gtk_text_buffer_place_cursor(buf, &iter);

    tab_update_label(app.active_tab);
    syntax_highlight(t);
    status_update();
}

static void editor_save_current(void) {
    Tab *t = active_tab();
    if (!t) return;

    if (!t->path[0]) {
        /* save as dialog */
        GtkWidget *dlg = gtk_file_chooser_dialog_new(
            "Save File", GTK_WINDOW(app.window),
            GTK_FILE_CHOOSER_ACTION_SAVE,
            "_Cancel", GTK_RESPONSE_CANCEL,
            "_Save",   GTK_RESPONSE_ACCEPT, NULL);
        gtk_file_chooser_set_current_name(GTK_FILE_CHOOSER(dlg), t->display);
        if (gtk_dialog_run(GTK_DIALOG(dlg)) == GTK_RESPONSE_ACCEPT) {
            gchar *fn = gtk_file_chooser_get_filename(GTK_FILE_CHOOSER(dlg));
            snprintf(t->path, sizeof(t->path), "%s", fn);
            char *base = g_path_get_basename(fn);
            snprintf(t->display, sizeof(t->display), "%s", base);
            g_free(base); g_free(fn);
        }
        gtk_widget_destroy(dlg);
        if (!t->path[0]) return;
    }

    GtkTextBuffer *buf = gtk_text_view_get_buffer(GTK_TEXT_VIEW(t->view));
    GtkTextIter s, e;
    gtk_text_buffer_get_start_iter(buf, &s);
    gtk_text_buffer_get_end_iter(buf, &e);
    gchar *text = gtk_text_buffer_get_text(buf, &s, &e, FALSE);
    GError *err = NULL;
    g_file_set_contents(t->path, text, -1, &err);
    if (err) { g_error_free(err); }
    g_free(text);

    t->modified = FALSE;
    t->is_new   = FALSE;
    tab_update_label(app.active_tab);
    status_update();
}

/* ── hep panel ──────────────────────────────────────────────────────────── */

static void hep_append(const char *text, const char *color_hex) {
    GtkTextBuffer *buf = gtk_text_view_get_buffer(GTK_TEXT_VIEW(app.hep_view));
    GtkTextIter end;
    gtk_text_buffer_get_end_iter(buf, &end);

    if (color_hex) {
        static int tag_count = 0;
        char tag_name[32];
        snprintf(tag_name, sizeof(tag_name), "col_%d", tag_count++);
        gtk_text_buffer_create_tag(buf, tag_name, "foreground", color_hex, NULL);
        gtk_text_buffer_insert_with_tags_by_name(buf, &end, text, -1, tag_name, NULL);
    } else {
        gtk_text_buffer_insert(buf, &end, text, -1);
    }

    /* scroll to end */
    gtk_text_buffer_get_end_iter(buf, &end);
    gtk_text_view_scroll_to_iter(GTK_TEXT_VIEW(app.hep_view), &end, 0, FALSE, 0, 0);
}

static void hep_run(const char *cmd, gboolean clear) {
    if (clear) {
        GtkTextBuffer *buf = gtk_text_view_get_buffer(GTK_TEXT_VIEW(app.hep_view));
        gtk_text_buffer_set_text(buf, "", 0);
    }

    char header[512];
    snprintf(header, sizeof(header), "$ hep %s\n", cmd);
    hep_append(header, COL_FG_DIM);

    char full_cmd[MAX_CMD];
    snprintf(full_cmd, sizeof(full_cmd), "hep %s", cmd);
    char *output = run_capture(full_cmd);

    /* basic ANSI stripping and colouring */
    /* for diff output, colour +/- lines */
    char *line = output;
    while (line && *line) {
        char *nl = strchr(line, '\n');
        int len = nl ? (int)(nl - line) : (int)strlen(line);
        char buf_line[4096];
        int copy = MIN(len, 4095);
        memcpy(buf_line, line, copy);
        buf_line[copy] = '\0';

        const char *col = NULL;
        if (buf_line[0] == '+' && buf_line[1] != '+') col = COL_GREEN;
        else if (buf_line[0] == '-' && buf_line[1] != '-') col = COL_RED;
        else if (strncmp(buf_line, "@@", 2) == 0) col = COL_ACCENT;
        else if (strncmp(buf_line, "error", 5) == 0) col = COL_RED;
        else if (strncmp(buf_line, "warning", 7) == 0) col = COL_YELLOW;

        hep_append(buf_line, col);
        hep_append("\n", NULL);
        line = nl ? nl + 1 : NULL;
    }
    free(output);
    hep_refresh_status();
    status_update();
}

static void hep_entry_activate_cb(GtkEntry *entry, gpointer data) {
    (void)data;
    const char *text = gtk_entry_get_text(entry);
    if (!text || !*text) return;
    hep_run(text, FALSE);
    gtk_entry_set_text(entry, "");
}

static void btn_status_cb(GtkButton *b, gpointer d)   { (void)b;(void)d; hep_run("light",  TRUE); }
static void btn_diff_cb(GtkButton *b, gpointer d)     { (void)b;(void)d; hep_run("compete -l", TRUE); }
static void btn_log_cb(GtkButton *b, gpointer d)      { (void)b;(void)d; hep_run("short",  TRUE); }
static void btn_print_cb(GtkButton *b, gpointer d)    { (void)b;(void)d; hep_run("aaa",    FALSE); hep_run("light", FALSE); }

static void btn_commit_cb(GtkButton *b, gpointer d) {
    (void)b;(void)d;
    GtkWidget *dlg = gtk_dialog_new_with_buttons(
        "Commit", GTK_WINDOW(app.window),
        GTK_DIALOG_MODAL,
        "_Cancel", GTK_RESPONSE_CANCEL,
        "_Commit", GTK_RESPONSE_ACCEPT, NULL);
    GtkWidget *content = gtk_dialog_get_content_area(GTK_DIALOG(dlg));
    GtkWidget *lbl = gtk_label_new("Commit message:");
    GtkWidget *entry = gtk_entry_new();
    gtk_entry_set_width_chars(GTK_ENTRY(entry), 50);
    gtk_box_pack_start(GTK_BOX(content), lbl,   FALSE, FALSE, 4);
    gtk_box_pack_start(GTK_BOX(content), entry, FALSE, FALSE, 4);
    gtk_widget_show_all(dlg);
    if (gtk_dialog_run(GTK_DIALOG(dlg)) == GTK_RESPONSE_ACCEPT) {
        const char *msg = gtk_entry_get_text(GTK_ENTRY(entry));
        if (msg && *msg) {
            char cmd[MAX_CMD];
            snprintf(cmd, sizeof(cmd), "aaa && wave -m \"%s\"", msg);
            hep_run(cmd, FALSE);
        }
    }
    gtk_widget_destroy(dlg);
}

static void btn_push_cb(GtkButton *b, gpointer d) {
    (void)b;(void)d;
    hep_run("send", FALSE);
}

/* menu item activate wrapper for hep commands */
static void hep_menu_cb(GtkMenuItem *mi, gpointer cmd) {
    (void)mi;
    hep_run((const char *)cmd, TRUE);
}

/* ── status bar ─────────────────────────────────────────────────────────── */

static void status_update(void) {
    /* branch */
    if (app.hep_available && app.hep_branch[0]) {
        char branch_txt[300];
        snprintf(branch_txt, sizeof(branch_txt), " ⎇  %s", app.hep_branch);
        gtk_label_set_text(GTK_LABEL(app.lbl_branch), branch_txt);
    } else {
        gtk_label_set_text(GTK_LABEL(app.lbl_branch), "");
    }

    /* modified count */
    if (app.hep_modified_count > 0) {
        char mod_txt[64];
        snprintf(mod_txt, sizeof(mod_txt), " M:%d ", app.hep_modified_count);
        gtk_label_set_text(GTK_LABEL(app.lbl_modified), mod_txt);
    } else {
        gtk_label_set_text(GTK_LABEL(app.lbl_modified), "");
    }

    /* file type */
    Tab *t = active_tab();
    if (t && t->path[0]) {
        const char *ext = strrchr(t->path, '.');
        const char *ft = ext ? ext + 1 : "text";
        gtk_label_set_text(GTK_LABEL(app.lbl_filetype), ft);
    } else {
        gtk_label_set_text(GTK_LABEL(app.lbl_filetype), "text");
    }

    /* window title */
    if (t && t->path[0]) {
        char title[512];
        snprintf(title, sizeof(title), "%s — hep-edit", t->display);
        gtk_window_set_title(GTK_WINDOW(app.window), title);
    } else {
        gtk_window_set_title(GTK_WINDOW(app.window), "hep-edit");
    }
}

/* ── menu / keyboard ────────────────────────────────────────────────────── */

static void menu_new_cb(GtkMenuItem *m, gpointer d)    { (void)m;(void)d; editor_new_tab(); }
static void menu_save_cb(GtkMenuItem *m, gpointer d)   { (void)m;(void)d; editor_save_current(); }

static void menu_open_cb(GtkMenuItem *m, gpointer d) {
    (void)m;(void)d;
    GtkWidget *dlg = gtk_file_chooser_dialog_new(
        "Open File", GTK_WINDOW(app.window),
        GTK_FILE_CHOOSER_ACTION_OPEN,
        "_Cancel", GTK_RESPONSE_CANCEL,
        "_Open",   GTK_RESPONSE_ACCEPT, NULL);
    if (gtk_dialog_run(GTK_DIALOG(dlg)) == GTK_RESPONSE_ACCEPT) {
        gchar *fn = gtk_file_chooser_get_filename(GTK_FILE_CHOOSER(dlg));
        editor_open_file(fn);
        g_free(fn);
    }
    gtk_widget_destroy(dlg);
}

static void menu_open_folder_cb(GtkMenuItem *m, gpointer d) {
    (void)m;(void)d;
    GtkWidget *dlg = gtk_file_chooser_dialog_new(
        "Open Folder", GTK_WINDOW(app.window),
        GTK_FILE_CHOOSER_ACTION_SELECT_FOLDER,
        "_Cancel", GTK_RESPONSE_CANCEL,
        "_Open",   GTK_RESPONSE_ACCEPT, NULL);
    if (gtk_dialog_run(GTK_DIALOG(dlg)) == GTK_RESPONSE_ACCEPT) {
        gchar *fn = gtk_file_chooser_get_filename(GTK_FILE_CHOOSER(dlg));
        snprintf(app.root_dir, sizeof(app.root_dir), "%s", fn);
        tree_populate(fn);
        hep_refresh_status();
        status_update();
        g_free(fn);
    }
    gtk_widget_destroy(dlg);
}

static void menu_quit_cb(GtkMenuItem *m, gpointer d) {
    (void)m;(void)d;
    gtk_main_quit();
}

static void menu_about_cb(GtkMenuItem *m, gpointer d) {
    (void)m;(void)d;
    GtkWidget *dlg = gtk_about_dialog_new();
    gtk_about_dialog_set_program_name(GTK_ABOUT_DIALOG(dlg), "hep-edit");
    gtk_about_dialog_set_version(GTK_ABOUT_DIALOG(dlg), APP_VERSION);
    gtk_about_dialog_set_comments(GTK_ABOUT_DIALOG(dlg),
        "A VSCode-style editor for the hep ecosystem");
    gtk_dialog_run(GTK_DIALOG(dlg));
    gtk_widget_destroy(dlg);
}

static void notebook_switch_cb(GtkNotebook *nb, GtkWidget *page,
                                guint page_num, gpointer data) {
    (void)nb;(void)page;(void)data;
    app.active_tab = (int)page_num;
    status_update();
}

static gboolean key_press_cb(GtkWidget *widget, GdkEventKey *event, gpointer data) {
    (void)widget;(void)data;
    gboolean ctrl  = (event->state & GDK_CONTROL_MASK) != 0;
    gboolean shift = (event->state & GDK_SHIFT_MASK)   != 0;

    if (ctrl && event->keyval == GDK_KEY_s) {
        editor_save_current();
        return TRUE;
    }
    if (ctrl && event->keyval == GDK_KEY_n) {
        editor_new_tab();
        return TRUE;
    }
    if (ctrl && event->keyval == GDK_KEY_o) {
        menu_open_cb(NULL, NULL);
        return TRUE;
    }
    if (ctrl && event->keyval == GDK_KEY_w) {
        if (app.active_tab >= 0)
            tab_close_clicked_cb(NULL, GINT_TO_POINTER(app.active_tab));
        return TRUE;
    }
    if (ctrl && event->keyval == GDK_KEY_Tab) {
        int n = gtk_notebook_get_n_pages(GTK_NOTEBOOK(app.notebook));
        if (n > 0)
            gtk_notebook_set_current_page(GTK_NOTEBOOK(app.notebook),
                                          (app.active_tab + 1) % n);
        return TRUE;
    }
    if (ctrl && shift && event->keyval == GDK_KEY_grave) {
        /* toggle terminal visibility */
        if (gtk_widget_is_visible(app.term_scroll))
            gtk_widget_hide(app.term_scroll);
        else
            gtk_widget_show(app.term_scroll);
        return TRUE;
    }
    return FALSE;
}

/* ── terminal (VTE) ─────────────────────────────────────────────────────── */

static GtkWidget *build_terminal(void) {
    GtkWidget *term = vte_terminal_new();
    VteTerminal *vte = VTE_TERMINAL(term);

    /* colours */
    GdkRGBA fg, bg;
    gdk_rgba_parse(&fg, COL_FG);
    gdk_rgba_parse(&bg, COL_BG);
    vte_terminal_set_colors(vte, &fg, &bg, NULL, 0);
    vte_terminal_set_font_scale(vte, 0.9);

    /* spawn shell */
    char *argv[] = { g_strdup(g_getenv("SHELL") ?: "/bin/bash"), NULL };
    char *envv[] = { NULL };
    vte_terminal_spawn_async(vte,
        VTE_PTY_DEFAULT,
        app.root_dir,
        argv, envv,
        G_SPAWN_DEFAULT,
        NULL, NULL, NULL,
        -1, NULL, NULL, NULL);
    g_free(argv[0]);

    app.terminal = term;
    return term;
}

/* ── layout construction ────────────────────────────────────────────────── */

static GtkWidget *build_sidebar(void) {
    GtkWidget *box = gtk_box_new(GTK_ORIENTATION_VERTICAL, 0);

    GtkWidget *header = gtk_label_new("EXPLORER");
    GtkStyleContext *sc = gtk_widget_get_style_context(header);
    gtk_style_context_add_class(sc, "sidebar-header");
    gtk_label_set_xalign(GTK_LABEL(header), 0);
    gtk_box_pack_start(GTK_BOX(box), header, FALSE, FALSE, 0);

    /* tree store: icon, name, full path, is_dir */
    app.tree_store = gtk_tree_store_new(N_COLS,
        GDK_TYPE_PIXBUF, G_TYPE_STRING, G_TYPE_STRING, G_TYPE_BOOLEAN);

    app.tree_view = gtk_tree_view_new_with_model(GTK_TREE_MODEL(app.tree_store));
    gtk_tree_view_set_headers_visible(GTK_TREE_VIEW(app.tree_view), FALSE);
    gtk_tree_view_set_show_expanders(GTK_TREE_VIEW(app.tree_view), TRUE);
    gtk_tree_view_set_activate_on_single_click(GTK_TREE_VIEW(app.tree_view), FALSE);

    GtkCellRenderer *icon_rend = gtk_cell_renderer_pixbuf_new();
    GtkCellRenderer *text_rend = gtk_cell_renderer_text_new();
    g_object_set(text_rend, "foreground", COL_FG, NULL);

    GtkTreeViewColumn *col = gtk_tree_view_column_new();
    gtk_tree_view_column_pack_start(col, icon_rend, FALSE);
    gtk_tree_view_column_pack_start(col, text_rend, TRUE);
    gtk_tree_view_column_add_attribute(col, icon_rend, "pixbuf", COL_ICON);
    gtk_tree_view_column_add_attribute(col, text_rend, "text",   COL_NAME);
    gtk_tree_view_append_column(GTK_TREE_VIEW(app.tree_view), col);

    g_signal_connect(app.tree_view, "row-activated",
                     G_CALLBACK(tree_row_activated_cb), NULL);

    app.tree_scroll = gtk_scrolled_window_new(NULL, NULL);
    gtk_scrolled_window_set_policy(GTK_SCROLLED_WINDOW(app.tree_scroll),
                                   GTK_POLICY_AUTOMATIC, GTK_POLICY_AUTOMATIC);
    gtk_container_add(GTK_CONTAINER(app.tree_scroll), app.tree_view);
    gtk_box_pack_start(GTK_BOX(box), app.tree_scroll, TRUE, TRUE, 0);

    gtk_widget_set_size_request(box, 220, -1);
    return box;
}

static GtkWidget *build_hep_panel(void) {
    GtkWidget *box = gtk_box_new(GTK_ORIENTATION_VERTICAL, 0);
    gtk_style_context_add_class(gtk_widget_get_style_context(box), "hep-panel");

    /* header */
    GtkWidget *header = gtk_label_new("HEP");
    gtk_style_context_add_class(gtk_widget_get_style_context(header), "sidebar-header");
    gtk_label_set_xalign(GTK_LABEL(header), 0);
    gtk_box_pack_start(GTK_BOX(box), header, FALSE, FALSE, 0);

    /* toolbar */
    app.hep_toolbar = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 4);
    gtk_widget_set_margin_start(app.hep_toolbar, 6);
    gtk_widget_set_margin_end(app.hep_toolbar, 6);
    gtk_widget_set_margin_top(app.hep_toolbar, 4);
    gtk_widget_set_margin_bottom(app.hep_toolbar, 4);

    struct { const char *label; GCallback cb; } btns[] = {
        { "status",  G_CALLBACK(btn_status_cb) },
        { "diff",    G_CALLBACK(btn_diff_cb)   },
        { "log",     G_CALLBACK(btn_log_cb)    },
        { "stage all", G_CALLBACK(btn_print_cb)},
        { "commit",  G_CALLBACK(btn_commit_cb) },
        { "push",    G_CALLBACK(btn_push_cb)   },
    };
    for (int i = 0; i < (int)(sizeof(btns)/sizeof(btns[0])); i++) {
        GtkWidget *b = gtk_button_new_with_label(btns[i].label);
        gtk_style_context_add_class(gtk_widget_get_style_context(b), "hep-btn");
        g_signal_connect(b, "clicked", btns[i].cb, NULL);
        gtk_box_pack_start(GTK_BOX(app.hep_toolbar), b, FALSE, FALSE, 0);
    }
    gtk_box_pack_start(GTK_BOX(box), app.hep_toolbar, FALSE, FALSE, 0);

    /* output view */
    app.hep_view = gtk_text_view_new();
    gtk_text_view_set_editable(GTK_TEXT_VIEW(app.hep_view), FALSE);
    gtk_text_view_set_monospace(GTK_TEXT_VIEW(app.hep_view), TRUE);
    gtk_text_view_set_left_margin(GTK_TEXT_VIEW(app.hep_view), 8);
    gtk_text_view_set_wrap_mode(GTK_TEXT_VIEW(app.hep_view), GTK_WRAP_CHAR);

    app.hep_scroll = gtk_scrolled_window_new(NULL, NULL);
    gtk_scrolled_window_set_policy(GTK_SCROLLED_WINDOW(app.hep_scroll),
                                   GTK_POLICY_AUTOMATIC, GTK_POLICY_AUTOMATIC);
    gtk_container_add(GTK_CONTAINER(app.hep_scroll), app.hep_view);
    gtk_box_pack_start(GTK_BOX(box), app.hep_scroll, TRUE, TRUE, 0);

    /* command entry */
    GtkWidget *entry_box = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 4);
    gtk_widget_set_margin_start(entry_box, 6);
    gtk_widget_set_margin_end(entry_box, 6);
    gtk_widget_set_margin_top(entry_box, 4);
    gtk_widget_set_margin_bottom(entry_box, 4);

    GtkWidget *prompt_lbl = gtk_label_new("hep");
    gtk_style_context_add_class(gtk_widget_get_style_context(prompt_lbl), "branch-label");
    app.hep_entry = gtk_entry_new();
    gtk_entry_set_placeholder_text(GTK_ENTRY(app.hep_entry), "type a hep command…");
    g_signal_connect(app.hep_entry, "activate", G_CALLBACK(hep_entry_activate_cb), NULL);
    gtk_box_pack_start(GTK_BOX(entry_box), prompt_lbl,    FALSE, FALSE, 0);
    gtk_box_pack_start(GTK_BOX(entry_box), app.hep_entry, TRUE,  TRUE,  0);
    gtk_box_pack_start(GTK_BOX(box), entry_box, FALSE, FALSE, 0);

    gtk_widget_set_size_request(box, -1, 180);
    return box;
}

static GtkWidget *build_statusbar(void) {
    GtkWidget *bar = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 0);
    gtk_style_context_add_class(gtk_widget_get_style_context(bar), "statusbar");

    app.lbl_branch   = gtk_label_new("");
    app.lbl_modified = gtk_label_new("");
    app.lbl_position = gtk_label_new("Ln 1, Col 1");
    app.lbl_filetype = gtk_label_new("text");

    gtk_style_context_add_class(gtk_widget_get_style_context(app.lbl_branch),   "branch-label");
    gtk_style_context_add_class(gtk_widget_get_style_context(app.lbl_modified), "modified-label");
    gtk_style_context_add_class(gtk_widget_get_style_context(app.lbl_branch),   "statusbar");
    gtk_style_context_add_class(gtk_widget_get_style_context(app.lbl_modified), "statusbar");
    gtk_style_context_add_class(gtk_widget_get_style_context(app.lbl_position), "statusbar");
    gtk_style_context_add_class(gtk_widget_get_style_context(app.lbl_filetype), "statusbar");

    gtk_box_pack_start(GTK_BOX(bar), app.lbl_branch,   FALSE, FALSE, 0);
    gtk_box_pack_start(GTK_BOX(bar), app.lbl_modified, FALSE, FALSE, 0);
    /* spacer */
    GtkWidget *spacer = gtk_label_new("");
    gtk_box_pack_start(GTK_BOX(bar), spacer, TRUE, TRUE, 0);
    gtk_box_pack_start(GTK_BOX(bar), app.lbl_filetype, FALSE, FALSE, 0);
    gtk_box_pack_start(GTK_BOX(bar), app.lbl_position, FALSE, FALSE, 0);

    return bar;
}

static GtkWidget *build_menubar(void) {
    GtkWidget *bar = gtk_menu_bar_new();

    /* File menu */
    GtkWidget *file_item = gtk_menu_item_new_with_mnemonic("_File");
    GtkWidget *file_menu = gtk_menu_new();
    gtk_menu_item_set_submenu(GTK_MENU_ITEM(file_item), file_menu);

    struct { const char *label; GCallback cb; const char *accel; } file_items[] = {
        { "_New File",      G_CALLBACK(menu_new_cb),         "<Ctrl>N" },
        { "_Open File…",    G_CALLBACK(menu_open_cb),        "<Ctrl>O" },
        { "Open _Folder…",  G_CALLBACK(menu_open_folder_cb), NULL      },
        { NULL, NULL, NULL },  /* separator */
        { "_Save",          G_CALLBACK(menu_save_cb),        "<Ctrl>S" },
        { NULL, NULL, NULL },
        { "_Quit",          G_CALLBACK(menu_quit_cb),        "<Ctrl>Q" },
    };
    for (int i = 0; i < (int)(sizeof(file_items)/sizeof(file_items[0])); i++) {
        if (!file_items[i].label) {
            gtk_menu_shell_append(GTK_MENU_SHELL(file_menu), gtk_separator_menu_item_new());
            continue;
        }
        GtkWidget *item = gtk_menu_item_new_with_mnemonic(file_items[i].label);
        g_signal_connect(item, "activate", file_items[i].cb, NULL);
        gtk_menu_shell_append(GTK_MENU_SHELL(file_menu), item);
    }
    gtk_menu_shell_append(GTK_MENU_SHELL(bar), file_item);

    /* hep menu */
    GtkWidget *hep_item = gtk_menu_item_new_with_mnemonic("_hep");
    GtkWidget *hep_menu = gtk_menu_new();
    gtk_menu_item_set_submenu(GTK_MENU_ITEM(hep_item), hep_menu);

    struct { const char *label; const char *cmd; } hep_items[] = {
        { "_Status (light)",     "light"       },
        { "_Diff (compete -l)",  "compete -l"  },
        { "_Log (short)",        "short"       },
        { "_Stage All (aaa)",    "aaa"         },
        { "_GPU (graph log)",    "gpu"         },
        { "_Bridge (export md)", "bridge"      },
        { "_Hotel (stats)",      "hotel"       },
    };
    for (int i = 0; i < (int)(sizeof(hep_items)/sizeof(hep_items[0])); i++) {
        GtkWidget *item = gtk_menu_item_new_with_mnemonic(hep_items[i].label);
        g_signal_connect(item, "activate",
                         G_CALLBACK(hep_menu_cb),
                         (gpointer)hep_items[i].cmd);
        gtk_menu_shell_append(GTK_MENU_SHELL(hep_menu), item);
    }
    gtk_menu_shell_append(GTK_MENU_SHELL(bar), hep_item);

    /* Help menu */
    GtkWidget *help_item = gtk_menu_item_new_with_mnemonic("_Help");
    GtkWidget *help_menu = gtk_menu_new();
    gtk_menu_item_set_submenu(GTK_MENU_ITEM(help_item), help_menu);
    GtkWidget *about_item = gtk_menu_item_new_with_mnemonic("_About");
    g_signal_connect(about_item, "activate", G_CALLBACK(menu_about_cb), NULL);
    gtk_menu_shell_append(GTK_MENU_SHELL(help_menu), about_item);
    gtk_menu_shell_append(GTK_MENU_SHELL(bar), help_item);

    return bar;
}

/* ── main window ────────────────────────────────────────────────────────── */

static void build_window(void) {
    app.window = gtk_window_new(GTK_WINDOW_TOPLEVEL);
    gtk_window_set_title(GTK_WINDOW(app.window), "hep-edit");
    gtk_window_set_default_size(GTK_WINDOW(app.window), 1400, 900);
    g_signal_connect(app.window, "destroy", G_CALLBACK(gtk_main_quit), NULL);
    g_signal_connect(app.window, "key-press-event", G_CALLBACK(key_press_cb), NULL);

    apply_css();

    GtkWidget *root_box = gtk_box_new(GTK_ORIENTATION_VERTICAL, 0);

    /* menubar */
    GtkWidget *menubar = build_menubar();
    gtk_box_pack_start(GTK_BOX(root_box), menubar, FALSE, FALSE, 0);

    /* horizontal pane: sidebar | right */
    app.paned_h = gtk_paned_new(GTK_ORIENTATION_HORIZONTAL);
    gtk_paned_set_position(GTK_PANED(app.paned_h), 230);

    /* sidebar */
    GtkWidget *sidebar = build_sidebar();
    gtk_paned_pack1(GTK_PANED(app.paned_h), sidebar, FALSE, FALSE);

    /* right side: editor paned (tabs | hep panel) | terminal */
    app.paned_v = gtk_paned_new(GTK_ORIENTATION_VERTICAL);
    gtk_paned_set_position(GTK_PANED(app.paned_v), 650);

    /* editor + hep panel (vertical pane) */
    app.paned_edit = gtk_paned_new(GTK_ORIENTATION_VERTICAL);
    gtk_paned_set_position(GTK_PANED(app.paned_edit), 500);

    /* notebook (tabs) */
    app.notebook = gtk_notebook_new();
    gtk_notebook_set_scrollable(GTK_NOTEBOOK(app.notebook), TRUE);
    gtk_notebook_set_tab_pos(GTK_NOTEBOOK(app.notebook), GTK_POS_TOP);
    g_signal_connect(app.notebook, "switch-page",
                     G_CALLBACK(notebook_switch_cb), NULL);
    gtk_paned_pack1(GTK_PANED(app.paned_edit), app.notebook, TRUE, TRUE);

    /* hep panel */
    GtkWidget *hep_panel = build_hep_panel();
    gtk_paned_pack2(GTK_PANED(app.paned_edit), hep_panel, FALSE, FALSE);

    gtk_paned_pack1(GTK_PANED(app.paned_v), app.paned_edit, TRUE, TRUE);

    /* terminal */
    GtkWidget *term = build_terminal();
    app.term_scroll = gtk_scrolled_window_new(NULL, NULL);
    gtk_scrolled_window_set_policy(GTK_SCROLLED_WINDOW(app.term_scroll),
                                   GTK_POLICY_AUTOMATIC, GTK_POLICY_AUTOMATIC);
    gtk_container_add(GTK_CONTAINER(app.term_scroll), term);
    gtk_widget_set_size_request(app.term_scroll, -1, 200);
    gtk_paned_pack2(GTK_PANED(app.paned_v), app.term_scroll, FALSE, FALSE);

    gtk_paned_pack2(GTK_PANED(app.paned_h), app.paned_v, TRUE, TRUE);

    gtk_box_pack_start(GTK_BOX(root_box), app.paned_h, TRUE, TRUE, 0);

    /* status bar */
    GtkWidget *statusbar = build_statusbar();
    gtk_box_pack_start(GTK_BOX(root_box), statusbar, FALSE, FALSE, 0);

    gtk_container_add(GTK_CONTAINER(app.window), root_box);
    gtk_widget_show_all(app.window);
}

/* ── entry point ────────────────────────────────────────────────────────── */

int main(int argc, char **argv) {
    gtk_init(&argc, &argv);

    memset(&app, 0, sizeof(app));
    app.active_tab = -1;

    /* determine root dir */
    if (argc > 1 && is_directory(argv[1])) {
        snprintf(app.root_dir, sizeof(app.root_dir), "%s", argv[1]);
    } else {
        char *cwd = getcwd(NULL, 0);
        snprintf(app.root_dir, sizeof(app.root_dir), "%s", cwd ? cwd : ".");
        free(cwd);
        /* if a file was given, open it */
    }

    /* check hep is available */
    app.hep_available = (system("which hep > /dev/null 2>&1") == 0);

    build_window();
    tree_populate(app.root_dir);

    /* open file(s) from argv */
    for (int i = 1; i < argc; i++) {
        if (!is_directory(argv[i]) && file_exists(argv[i]))
            editor_open_file(argv[i]);
    }

    if (app.ntabs == 0) editor_new_tab();

    hep_refresh_status();
    status_update();

    /* initial hep status in panel */
    if (app.hep_available)
        hep_run("light", TRUE);
    else
        hep_append("hep not found in PATH — install hep to use VCS features\n", COL_FG_DIM);

    gtk_main();
    return 0;
}
