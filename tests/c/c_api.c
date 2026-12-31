/*
 * LaVista: A Modern Platform for C++ Desktop Apps.
 *
 * Copyright (C) 2026 I-A-S (ias@iasoft.dev)
 * Copyright (C) 2026 IASoft (PVT) LTD (contact@iasoft.dev)
 *
 * This source code is licensed under the Apache License, Version 2.0.
 * A copy of this license is included in the LICENSE file at the root of this project,
 * and is also available at <https://www.apache.org/licenses/LICENSE-2.0>.
 */

/* Uses the C API as a C99 program does. With a folder of a page in LAVISTA_WINDOW_TEST_PAGE it opens a real window. */

/* Microsoft's compiler warns about functions of standard C, such as getenv(). */
#ifndef _CRT_SECURE_NO_WARNINGS
#  define _CRT_SECURE_NO_WARNINGS
#endif

#include <lavista/lavista.h>

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static int failures = 0;

static void expect(bool is_right, const char *what)
{
  if (is_right)
    return;
  ++failures;
  printf("FAILED: %s\n", what);
}

static void works(LavistaStatus status, LavistaError **error, const char *what)
{
  if (status != LAVISTA_STATUS_OK)
  {
    ++failures;
    printf("FAILED: %s: %s: %s\n", what, lavista_status_name(status), lavista_error_get_message(*error).data);
  }
  lavista_error_destroy(*error);
  *error = NULL;
}

static void expect_text(LavistaString *text, const char *wanted)
{
  expect(text != NULL && strcmp(lavista_string_get_text(text).data, wanted) == 0, wanted);
  lavista_string_destroy(text);
}

static void count_up(void *user_data)
{
  ++*(int *) user_data;
}

static void on_event(void *user_data, LavistaText arguments)
{
  (void) user_data;
  (void) arguments;
}

static void test_values(void)
{
  const char *const words[] = {"a", "b\"c", NULL};
  const int32_t ints[] = {1, -2};
  const float floats[] = {0.5f};

  expect(lavista_version() == LAVISTA_HEADER_VERSION, "the version");
  expect(lavista_check_version(LAVISTA_HEADER_VERSION) == LAVISTA_STATUS_OK, "the header fits");
  expect(lavista_check_version(LAVISTA_MAKE_VERSION(900, 0, 0)) == LAVISTA_STATUS_UNSUPPORTED, "another one does not");
  expect(strcmp(lavista_status_name(LAVISTA_STATUS_NOT_FOUND), "not_found") == 0, "the name of a status");
  expect(!lavista_supports(-1) && !lavista_supports(1000), "capabilities that nobody knows");

  expect_text(lavista_json_escape_for_string_literal("a\"b\n"), "\"a\\\"b\\n\"");
  expect_text(lavista_json_escape_for_string_literal(NULL), "\"\"");
  expect_text(lavista_json_encode_strings(words, 3), "[\"a\",\"b\\\"c\",\"\"]");
  expect_text(lavista_json_encode_ints(ints, 2), "[1,-2]");
  expect_text(lavista_json_encode_floats(floats, 1), "[0.5]");
  expect_text(lavista_json_encode_ints(NULL, 0), "[]");

  /* Nothing at all is fine. */
  lavista_string_destroy(NULL);
  lavista_string_list_destroy(NULL);
  lavista_error_destroy(NULL);
  lavista_reply_set_json(NULL, NULL);
  expect(lavista_string_get_text(NULL).size == 0 && lavista_string_list_get_count(NULL) == 0, "nothing is empty");
  expect(lavista_string_list_get_text(NULL, 0).size == 0, "nothing in nothing");
}

/* What names no window gives a status, and the callback is given back. */
static void test_without_window(void)
{
  LavistaError *error = NULL;
  LavistaWindowOptions options = lavista_window_options_init();
  LavistaWindow window = 5;
  LavistaString *title = NULL;
  int32_t width = 7;
  int freed = 0;

  expect(lavista_window_show(0, &error) == LAVISTA_STATUS_NOT_FOUND, "0 is no window");
  expect(lavista_error_get_status(error) == LAVISTA_STATUS_NOT_FOUND, "the error says so as well");
  expect(lavista_error_get_message(error).size != 0, "with a text");
  lavista_error_destroy(error);
  expect(lavista_window_get_size(99, &width, NULL, NULL) == LAVISTA_STATUS_NOT_FOUND && width == 0, "its size");
  expect(lavista_window_get_title(99, &title, NULL) == LAVISTA_STATUS_NOT_FOUND && title == NULL, "its title");
  expect(lavista_window_get_title(99, NULL, NULL) == LAVISTA_STATUS_INVALID_ARGUMENT, "a title for nobody");
  expect(!lavista_window_update(99) && !lavista_window_has_input_focus(99), "it is closed");

  expect(lavista_window_bind_event(99, "x", on_event, &freed, count_up, NULL) == LAVISTA_STATUS_NOT_FOUND, "bind");
  expect(freed == 1, "freed after a failure");
  expect(lavista_window_bind_event(99, "x", NULL, &freed, count_up, NULL) == LAVISTA_STATUS_INVALID_ARGUMENT, "NULL");
  expect(freed == 2, "freed without a callback");

  options.struct_size = 0;
  expect(lavista_window_create(&options, &window, NULL) == LAVISTA_STATUS_INVALID_ARGUMENT, "options without a size");
  expect(window == 0, "no window");
  expect(lavista_window_create(NULL, NULL, NULL) == LAVISTA_STATUS_INVALID_ARGUMENT, "nowhere to put it");
}

/* ---- With a real window ---- */

typedef struct Page
{
  bool is_ready;
  bool has_answered;
  bool has_sum;
  bool has_drop;
  int freed;
  int changes;
} Page;

static void on_report(void *user_data, LavistaText arguments)
{
  Page *page = (Page *) user_data;
  expect(strlen(arguments.data) == arguments.size, "the arguments end in NUL");
  page->is_ready |= strstr(arguments.data, "ready") != NULL;
  page->has_sum |= strstr(arguments.data, "\\\"sum\\\":5") != NULL;
  page->has_answered |= strstr(arguments.data, "\\\"n\\\":7") != NULL;
  page->has_drop |= strstr(arguments.data, "\\\"count\\\":2") != NULL;
}

static void on_add(void *user_data, LavistaText arguments, LavistaReply *reply)
{
  int a = 0, b = 0;
  char text[32];
  (void) user_data;
  if (sscanf(arguments.data, "[%d,%d]", &a, &b) != 2)
    return;
  lavista_reply_set_json(reply, "null");
  snprintf(text, sizeof(text), "%d", a + b);
  lavista_reply_set_json(reply, text);
}

static void on_drop(void *user_data, LavistaText page_id, uint32_t x, uint32_t y, const LavistaText *paths,
                    uint32_t path_count, LavistaReply *reply)
{
  (void) user_data;
  expect(page_id.size != 0 && x == 3 && y == 4 && path_count == 2, "what was dropped");
  expect(strcmp(paths[1].data, "/b c") == 0 && paths[1].size == 4, "its path");
  lavista_reply_set_json(reply, "{\"count\":2}");
}

static void on_change(void *user_data, LavistaWindow window, LavistaWindowStateEventKind kind)
{
  expect(window != 0 && kind >= 0 && kind <= LAVISTA_WINDOW_STATE_EVENT_KIND_COLOR_SCHEME_CHANGED, "an event");
  ++((Page *) user_data)->changes;
}

static void free_page(void *user_data)
{
  ++((Page *) user_data)->freed;
}

static bool wait_for(LavistaWindow window, const bool *is_done)
{
  int i;
  for (i = 0; i < 1000 && !*is_done && lavista_window_update(window); ++i)
    lavista_window_wait_for_events(window, 20);
  return *is_done;
}

static void test_window(const char *folder)
{
  const char *const paths[] = {"/a", "/b c"};
  char icon[1024];
  Page page;
  LavistaError *error = NULL;
  LavistaWindow window = 0;
  LavistaString *text = NULL;
  LavistaWindowPlacement placement;
  LavistaDisplayInfo displays[4];
  LavistaWindowOptions options = lavista_window_options_init();
  uint32_t count = 0;
  int32_t width = 0;
  bool is_fullscreen = true;

  memset(&page, 0, sizeof(page));
  snprintf(icon, sizeof(icon), "%s/icon.png", folder);
  options.title = "LaVista C test";
  options.spa_bundle_path = folder;
  options.icon_path = icon;
  options.width = 700;
  options.height = 500;
  lavista_set_window_event_listener(on_change, &page, free_page);
  works(lavista_window_create(&options, &window, &error), &error, "open a window");
  if (window == 0)
    return;
  works(lavista_window_bind_event(window, "lv_test_report", on_report, &page, free_page, &error), &error, "an event");
  works(lavista_window_bind_function(window, "lv_test_add", on_add, NULL, NULL, &error), &error, "a function");
  expect(wait_for(window, &page.is_ready), "the page has loaded");
  expect(page.has_sum, "JavaScript got the reply of a C function");
  works(lavista_window_dispatch_event(window, "lv-test-ping", "{\"n\":7}", &error), &error, "send an event");
  expect(wait_for(window, &page.has_answered), "the page has answered");

  lavista_set_file_drop_resolver(on_drop, &page, free_page);
  works(lavista_window_inject_file_drop(window, 3, 4, paths, 2, &text, &error), &error, "drop two files");
  expect_text(text, "{\"count\":2}");
  expect(wait_for(window, &page.has_drop), "the page knows of the files");
  lavista_set_file_drop_resolver(NULL, NULL, NULL);
  expect(page.freed == 1, "the drop handler is given back");

  works(lavista_window_set_title(window, "Renamed", &error), &error, "rename it");
  works(lavista_window_get_title(window, &text, &error), &error, "read the title");
  expect_text(text, "Renamed");
  works(lavista_window_get_size(window, &width, NULL, &error), &error, "read the size");
  expect(width > 0, "the size");
  works(lavista_window_get_placement(window, &placement, &error), &error, "read the placement");
  works(lavista_window_is_fullscreen(window, &is_fullscreen, &error), &error, "fullscreen?");
  expect(!is_fullscreen, "not fullscreen");
  works(lavista_window_set_titlebar_theme(window, "#181818", NULL, NULL, &error), &error, "color the title bar");
  works(lavista_window_set_drag_strip(window, NULL, &error), &error, "a strip to drag");
  works(lavista_list_displays(displays, 4, &count, &error), &error, "list the displays");
  expect(count >= 1 && displays[0].width > 0, "a display");

  works(lavista_window_unbind_function(window, "lv_test_add", &error), &error, "unbind the function");
  works(lavista_window_destroy(window, &error), &error, "close it");
  expect(lavista_window_destroy(window, NULL) == LAVISTA_STATUS_NOT_FOUND, "only once");
  expect(page.freed == 2, "the callback went with its window");
  lavista_set_window_event_listener(NULL, NULL, NULL);
  expect(page.freed == 3, "the listener is given back");
}

int main(void)
{
  const char *folder = getenv("LAVISTA_WINDOW_TEST_PAGE");
  test_values();
  test_without_window();
  if (folder != NULL)
    test_window(folder);
  if (failures == 0)
    printf(folder != NULL ? "passed, with a window\n" : "passed, without a window\n");
  return failures == 0 ? 0 : 1;
}
