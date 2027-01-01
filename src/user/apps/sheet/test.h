/* test.h - sheet --test: keys and clicks fed to a window never shown. A
   part of sheet.c. */

static int failures;
static void check(int ok, const char *what)
{
    printf("sheet: %s %s\n", ok ? "PASS" : "FAIL", what);
    failures += !ok;
}

static void type(const char *s)         /* \n Enter, \t Tab */
{
    for (; *s; s++) {
        char t[2] = { *s, '\0' };
        if (*s == '\n') mgf_feed_key(win, 0x1C, 0, 1, 0, "\n");
        else if (*s == '\t') mgf_feed_key(win, 0x0F, 0, 1, 0, "\t");
        else mgf_feed_key(win, 0x7F, 0, 1, 0, t);
    }
}
static void key(int scancode, int extended, int mods) { mgf_feed_key(win, scancode, extended, 1, mods, ""); }
enum { UP = 0x48, DOWN = 0x50, LEFT = 0x4B, RIGHT = 0x4D };

static int shows(int row, int col, const char *want)
{
    char t[SH_SHOWN];
    sh_shown(sheet, row, col, t, sizeof t, NULL);
    if (strcmp(t, want))
        printf("sheet: %d,%d shows \"%s\", not \"%s\"\n", row, col, t, want);
    return !strcmp(t, want);
}
static int has(int row, int col, const char *want)
{
    char t[1000];
    sh_input(sheet, row, col, t, sizeof t);
    if (strcmp(t, want))
        printf("sheet: %d,%d has \"%s\", not \"%s\"\n", row, col, t, want);
    return !strcmp(t, want);
}

static void at(int row, int col, int fx, int fy, int *x, int *y)        /* a place in a cell, in the window; fx, fy of 100 */
{
    MgfRect g = mgf_window_rect(grid), r = { 0, 0, 0, 0 };
    cell_rect(row, col, &r);
    *x = g.x + r.x + r.w * fx / 100;
    *y = g.y + r.y + r.h * fy / 100;
}
static void drag_mouse(int x0, int y0, int x1, int y1)
{
    mgf_feed_mouse(win, 0, x0, y0, 0, 0);
    mgf_feed_mouse(win, 1, x0, y0, 1, 0);
    mgf_feed_mouse(win, 0, (x0 + x1) / 2, (y0 + y1) / 2, 1, 0);
    mgf_feed_mouse(win, 0, x1, y1, 1, 0);
    mgf_feed_mouse(win, 2, x1, y1, 0, 0);
}

static long count(uint32_t rgb)
{
    int w, h;
    long n = 0;
    mgf_repaint(win);
    const uint32_t *p = mgf_window_pixels(win, &w, &h);
    MgfRect g = mgf_window_rect(grid);
    for (int y = g.y; y < g.y + g.h; y++)
        for (int x = g.x; x < g.x + g.w; x++)
            n += (p[(size_t)y * (size_t)w + (size_t)x] & 0xFFFFFF) == rgb;
    return n;
}

static int test(void)
{
    int x, y, x2, y2;
    ShRange r;
    quiet = 1;
    win = mgf_window_offscreen(1000, 700);
    if (!win)
        return 1;
    build();
    mgf_layout(win);
    saved = sh_serial(book);
    state_changed();
    mgf_set_focus(grid);
    mgf_repaint(win);
    check(count(0xFFFFFF) > 200000, "empty cells are painted");

    type("Item\tPrice\tPieces\nApple\t1.5\t4\nPear\t2.25\t2\nPlum\t0.5\t10\n");
    check(shows(0, 0, "Item") && shows(1, 1, "1.5") && shows(3, 2, "10") && cur()->row == 4 && cur()->col == 0, "Tab goes on, Enter to the next line's start");
    go_to_cell(1, 3, 0);
    type("=");
    key(LEFT, 1, 0);
    type("*");
    key(LEFT, 1, 0);
    key(LEFT, 1, 0);
    type("\n");
    check(has(1, 3, "=C2*B2") && shows(1, 3, "6"), "a formula by pointing with the arrows");
    go_to_cell(1, 3, 0);
    mgf_repaint(win);
    at(1, 3, 100, 100, &x, &y);
    at(3, 3, 50, 50, &x2, &y2);
    drag_mouse(x - 1, y - 1, x2, y2);
    check(has(3, 3, "=C4*B4") && shows(3, 3, "5") && shows(2, 3, "4.5"), "the handle fills the cells below");
    go_to_cell(4, 3, 0);
    act(A_SUM);
    type("\n");
    check(has(4, 3, "=SUM(D2:D4)") && shows(4, 3, "15.5"), "the sum of what is above");
    go_to_cell(5, 3, 0);
    type("=sum(");
    at(1, 1, 50, 50, &x, &y);
    at(3, 2, 50, 50, &x2, &y2);
    drag_mouse(x, y, x2, y2);
    type("\n");
    check(has(5, 3, "=SUM(B2:C4)") && shows(5, 3, "20.25"), "a range by the mouse; the missing bracket is added");
    go_to_cell(6, 3, 0);
    type("=B2");
    key(0x3E, 0, 0);
    key(0x3E, 0, 0);
    type("+AVER\t1,3)\n");
    check(has(6, 3, "=B$2+AVERAGE(1,3)") && shows(6, 3, "3.5"), "F4 and a function's name by Tab");
    go_to_cell(7, 0, 0);
    type("=1+*2\n");
    check(editing() && strstr(said, "cannot be understood"), "a wrong formula stays");
    key(1, 0, 0);
    check(!editing() && shows(7, 0, ""), "and Esc drops it");
    unsigned long before = sh_serial(book);
    go_to_cell(4, 3, 0);
    key(0x3C, 0, 0);
    type("\n");
    check(sh_serial(book) == before, "looked at and not changed: nothing changes");

    /* Selecting. */
    at(0, 0, 50, 50, &x, &y);
    at(3, 3, 50, 50, &x2, &y2);
    drag_mouse(x, y, x2, y2);
    r = selection();
    check(r.r0 == 0 && r.c0 == 0 && r.r1 == 3 && r.c1 == 3 && !strcmp(mgf_text(namebox), "A1:D4"), "the mouse selects a range");
    check(strstr(mgf_text(sums), "35.75") != NULL, "and its sum is told");
    go_to_cell(0, 0, 0);
    key(DOWN, 1, MGF_MOD_CTRL);
    check(cur()->row == 3, "Ctrl+Down goes to the last filled cell");
    key(DOWN, 1, MGF_MOD_CTRL);
    check(cur()->row == SH_ROWS - 1 && cell_rect(SH_ROWS - 1, 0, &(MgfRect){ 0 }), "and then to the end of the sheet");
    mgf_repaint(win);
    key(0x47, 1, MGF_MOD_CTRL);
    check(cur()->row == 0 && cur()->top == 0, "Ctrl+Home comes back");
    mgf_set_text(namebox, "D2:D4");
    on_name(namebox, NULL);
    mgf_set_text(namebox, "total");
    on_name(namebox, NULL);
    go_to_cell(8, 3, 0);
    type("=MAX(total)\n");
    check(shows(8, 3, "6"), "a name from the name box");

    /* Copying, moving, undoing. */
    select_range((ShRange){ 1, 0, 3, 3 }, 0);
    act(A_COPY);
    go_to_cell(10, 0, 0);
    act(A_PASTE);
    check(has(11, 3, "=C12*B12") && shows(12, 0, "Plum"), "copy and paste");
    act(A_UNDO);
    check(shows(12, 0, ""), "undone");
    select_range((ShRange){ 1, 3, 1, 3 }, 0);
    act(A_CUT);
    go_to_cell(1, 5, 0);
    act(A_PASTE);
    check(has(1, 5, "=C2*B2") && has(4, 3, "=SUM(D2:D4)") && shows(1, 3, ""), "cut and paste");
    act(A_UNDO);
    act(A_REDO);
    act(A_UNDO);
    check(shows(1, 3, "6") && shows(1, 5, ""), "undone, redone, undone");

    /* Looks. */
    select_range((ShRange){ 0, 0, 0, 3 }, 0);
    act(A_BOLD);
    long red = 0xFF0000, blue = 0x3060C0;
    restyle(set_fill, &blue);
    restyle(set_color, &red);
    go_to_cell(8, 8, 0);                /* (the selection has a tint of its own) */
    check(sh_style(sheet, 0, 2)->bold && count(0x3060C0) > 2000, "bold on a colour");
    select_range((ShRange){ 1, 1, 3, 1 }, 0);
    act(A_THOUSANDS);
    check(shows(1, 1, "1.50"), "two decimals");
    act(A_LESS_DIGITS);
    check(shows(2, 1, "2.3"), "one less");
    act(A_LESS_DIGITS);
    act(A_MORE_DIGITS);
    act(A_MORE_DIGITS);
    check(shows(2, 1, "2.25") && !strcmp(sh_style(sheet, 2, 1)->format, "#,##0.00"), "none, and two again");
    act(A_FIT_COLS);
    check(sh_col_width(sheet, 1) > 10 && sh_col_width(sheet, 1) < 60, "a column as wide as needed");

    /* A header's edge, dragged: the column gets wider. */
    double w = grid_geom()->col[1];
    at(0, 0, 100, 0, &x, &y);
    drag_mouse(x - 1, mgf_window_rect(grid).y + 5, x + 39, mgf_window_rect(grid).y + 5);
    check(fabs(grid_geom()->col[1] - w - 39) < 3, "a column's edge dragged");

    /* Rows, sorting, a filter. */
    select_range((ShRange){ 1, 0, 1, SH_COLS - 1 }, 0);
    act(A_INSERT_ROWS);
    check(shows(2, 0, "Apple") && has(5, 3, "=SUM(D3:D5)"), "a row comes in, formulas follow");
    act(A_DELETE_ROWS);
    check(shows(1, 0, "Apple"), "and goes");
    select_range((ShRange){ 0, 0, 3, 3 }, 0);
    cur()->col = 1;
    act(A_SORT_DOWN);
    check(shows(0, 0, "Item") && shows(1, 0, "Pear") && shows(3, 0, "Plum"), "sorted by the price");
    act(A_UNDO);
    select_range((ShRange){ 0, 0, 3, 3 }, 0);
    act(A_FILTER);
    check(sh_filter(sheet, &r) && r.r1 == 3 && r.c1 == 3, "a filter");
    act(A_FILTER);
    check(!sh_filter(sheet, &r), "and none");

    /* What was found in the review of December 2026. */
    go_to_cell(20, 0, 0);
    type("one\ntwo\nthree\nfour\n");
    go_to_cell(22, 0, 0);
    act(A_CUT);
    go_to_cell(20, 0, 0);
    act(A_INSERT_ROWS);
    go_to_cell(30, 0, 0);
    clip_set_text("", 0);
    act(A_PASTE);
    check(shows(23, 0, "three") && shows(24, 0, "four") && shows(22, 0, "two"), "a cut ends when rows move");
    act(A_UNDO);
    check(shows(22, 0, "three"), "and the row goes again");
    select_range((ShRange){ 20, 0, 23, 0 }, 0);
    act(A_CLEAR_ALL);
    go_to_cell(0, 0, 0);
    act(A_FILTER);
    sh_filter(sheet, &r);
    snprintf(want_of(sheet, 0, 1)->part, 100, "p");
    filter_apply();
    check(r.r1 >= 3 && sh_row_height(sheet, 1) >= 0 && sh_row_height(sheet, 2) >= 0, "a filter that all pass");
    snprintf(want_of(sheet, 0, 1)->part, 100, "pl");
    filter_apply();
    check(sh_row_height(sheet, 2) < 0 && sh_row_height(sheet, 1) >= 0, "Pear is hidden");
    select_range((ShRange){ 1, 1, 3, 1 }, 0);
    act(A_COPY);
    go_to_cell(1, 7, 0);
    act(A_PASTE);
    check(shows(1, 7, "1.50") && shows(2, 7, "") && shows(3, 7, "0.50"), "copy and paste leave hidden rows out");
    select_range((ShRange){ 1, 7, 3, 7 }, 0);
    act(A_FILL_DOWN);
    check(shows(3, 7, "1.50") && shows(2, 7, ""), "so does filling down");
    select_range((ShRange){ 1, 1, 3, 1 }, 0);
    act(A_DELETE);
    check(shows(1, 1, "") && has(2, 1, "2.25") && shows(3, 1, ""), "and clearing");
    act(A_UNDO);
    cur()->row = cur()->row1 = 1;
    key(0x1C, 0, 0);
    check(cur()->row == 3, "Enter passes them over");
    select_range((ShRange){ 1, 0, 3, 0 }, 0);
    act(A_CUT);
    check(!from.cut && strstr(said, "filter"), "cutting across them is refused");
    act(A_SORT_DOWN);
    check(shows(0, 0, "Item") && shows(1, 0, "Plum") && shows(2, 0, "Pear") && has(2, 1, "2.25") && sh_row_height(sheet, 2) < 0 && sh_row_height(sheet, 1) >= 0,
          "sorting takes whole rows, and Pear stays hidden");
    act(A_UNDO);
    check(shows(1, 0, "Apple") && has(1, 1, "1.5"), "undone at once");
    select_range((ShRange){ 0, 0, SH_ROWS - 1, 0 }, 0);
    act(A_INSERT_COLS);
    check(sh_filter(sheet, &r) && r.c0 == 1 && filter_on(sheet, 1) && !filter_on(sheet, 0), "the filter goes with its column");
    act(A_DELETE_COLS);
    act(A_FILTER);
    check(!sh_filter(sheet, &r) && sh_row_height(sheet, 2) >= 0 && filter_on(sheet, 0) == 0, "no filter: all rows are back");
    select_range((ShRange){ 1, 7, 3, 7 }, 0);
    act(A_CLEAR_ALL);
    /* Whole columns: no million cells. */
    go_to_cell(1, 1, 0);
    act(A_COPY);
    select_range((ShRange){ 0, 8, SH_ROWS - 1, 8 }, 0);
    act(A_PASTE);
    int used;
    sh_used(sheet, &used, NULL);
    check(used < 100 && shows(1, 8, "1.50"), "pasted on a column: as far as there is anything");
    act(A_UNDO);
    select_range((ShRange){ 1, 8, SH_ROWS - 1, 9 }, 0);
    act(A_BOLD);
    check(!sh_style(sheet, 1, 8)->bold && strstr(said, "500000"), "too many cells at once are refused");
    go_to_cell(40, 0, 0);
    act(A_PERCENT);
    type("-5\n");
    check(shows(40, 0, "-5%"), "-5 in a cell of percents");
    go_to_cell(40, 0, 0);
    type("50%\n");
    check(shows(40, 0, "50%"), "and 50% typed out");
    go_to_cell(40, 0, 0);
    act(A_CLEAR_ALL);
    /* Nearly the same numbers in a line chart: it ends. */
    go_to_cell(40, 0, 0);
    type("0.3\n=0.1+0.2\n");
    ShChart flat = { .type = SH_LINE_CHART, .width = 300, .height = 180, .row = 1, .col = 9, .n = 1 };
    strcpy(flat.series[0].values, "A41:A42");
    flat.series[0].color = -1;
    sh_set_chart(sheet, 0, &flat);
    cells_changed();
    mgf_repaint(win);
    sh_set_chart(sheet, 0, NULL);
    select_range((ShRange){ 40, 0, 41, 0 }, 0);
    act(A_CLEAR_ALL);
    go_to_cell(0, 0, 0);
    check(1, "a chart of nearly equal numbers is drawn");

    /* A chart. */
    ShChart c = { .width = 300, .height = 180, .legend = 1, .row = 10, .col = 0 };
    chart_series(&c, (ShRange){ 0, 0, 3, 2 }, 0, 1, 1);
    check(c.n == 2 && !strcmp(c.series[1].values, "$C$2:$C$4") && !strcmp(c.series[0].name, "$B$1"), "a chart's series from a range");
    check(sh_set_chart(sheet, 0, &c) == 0, "a chart");
    cells_changed();
    check(count((uint32_t)sh_chart_color(0)) > 200 && count((uint32_t)sh_chart_color(1)) > 1000, "its columns are painted");
    at(12, 1, 50, 50, &x, &y);
    drag_mouse(x, y, x + 100, y + 60);
    sh_chart(sheet, 0, &c);
    check(chart_selected() == 0 && (c.row > 10 || c.dy > 0) && (c.col > 0 || c.dx > 60), "and dragged");
    key(0x53, 1, 0);
    check(sh_charts(sheet) == 0, "Del removes it");
    act(A_UNDO);

    /* Sheets; a formula that points at another. */
    act(A_SHEET_ADD);
    check(sh_sheets(book) == 2 && sh_sheet_index(sheet) == 1, "another sheet");
    type("=");
    act(A_PREV_SHEET);
    at(1, 1, 50, 50, &x, &y);
    drag_mouse(x, y, x, y);
    type("*2\n");
    check(sh_sheet_index(sheet) == 1 && has(0, 0, "=Sheet1!B2*2") && shows(0, 0, "3"), "points at a cell of the first");
    act(A_PREV_SHEET);
    go_to_cell(1, 1, 0);
    act(A_FREEZE);
    for (int i = 0; i < 40; i++)
        key(DOWN, 1, 0);
    MgfRect a, b;
    check(cur()->top > 1 && cell_rect(0, 0, &a) && cell_rect(cur()->top, 0, &b) && b.y == a.y + a.h, "a frozen row stays");
    act(A_FREEZE);

    /* Finding. */
    go_to_cell(0, 0, 0);
    mgf_set_text(findtext, "plu");
    check(find(0) == 0 && cur()->row == 3 && cur()->col == 0, "found");
    mgf_set_text(withtext, "Che");
    mgf_set_text(findtext, "Plu");
    on_replace(NULL, (void *)1);
    check(shows(3, 0, "Chem"), "replaced");

    /* Files. */
    act(A_ZOOM_IN);
    act(A_ZOOM_1);
    check(store("/tmp/sheetapp.xlsx") == 0 && sh_serial(book) == saved, "saved");
    check(open_book("/tmp/sheetapp.xlsx") == 0 && sh_sheets(book) == 2 && shows(4, 3, "15.5") && sh_charts(sheet) == 1 && !strcmp(path, "/tmp/sheetapp.xlsx"), "and opened again");
    check(open_book("/etc/nothing.xlsx") == -1 && shows(4, 3, "15.5"), "a file that is not there changes nothing");
    FILE *f = fopen("/tmp/sheetapp.csv", "w");
    if (f) fclose(f);
    chmod("/tmp/sheetapp.csv", 0600);
    struct stat st;
    check(store("/tmp/sheetapp.csv") == 0 && stat("/tmp/sheetapp.csv", &st) == 0 && (st.st_mode & 0777) == 0600 && st.st_size > 20 && access("/tmp/sheetapp.csv.part", F_OK) != 0,
          "a CSV file keeps its mode");
    unlink("/tmp/sheetapp.csv");
    int pages = export_pdf(book, NULL, "/tmp/sheetapp.pdf", "sheetapp");
    check(pages == 2 && stat("/tmp/sheetapp.pdf", &st) == 0 && st.st_size > 3000, "two pages of PDF");
    unlink("/tmp/sheetapp.xlsx");
    unlink("/tmp/sheetapp.pdf");
    mgf_close(win);
    sh_free(book);
    printf(failures ? "sheet: %d FAILED\n" : "sheet: all passed\n", failures);
    return failures != 0;
}
