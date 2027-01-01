/*
 * sheettest - libsheet at every boot (docs/sheet.md): the functions against
 * results known from elsewhere (the examples in Excel's own documentation;
 * Python's math, statistics and datetime), what is typed and shown in four
 * languages, rows and columns in and out, copies, series, sorting, undo,
 * CSV, and how fast many cells are.
 *
 *   sheettest [FORMULA]        one formula's result, else the test
 */
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>

#include "sheet.h"

/* A formula may be a thousand brackets deep. */
extern const size_t posix_stack_size;
const size_t posix_stack_size = 4u << 20;

static int failed;
static void check(int ok, const char *what)
{
    if (!ok)
        failed++;
    printf("sheettest: %s %s\n", ok ? "PASS" : "FAIL", what);
}

static ShBook *b;
static ShSheet *s;

static const char *shown(ShSheet *sh, const char *cell)
{
    static char t[4][SH_SHOWN];
    static int i;
    ShRange r;
    i = (i + 1) % 4;
    if (sh_parse_range(cell, &r) != 0)
        return "?";
    sh_shown(sh, r.r0, r.c0, t[i], sizeof t[i], NULL);
    return t[i];
}
static const char *input(ShSheet *sh, const char *cell)
{
    static char t[4][SH_SHOWN];
    static int i;
    ShRange r;
    i = (i + 1) % 4;
    if (sh_parse_range(cell, &r) != 0)
        return "?";
    sh_input(sh, r.r0, r.c0, t[i], sizeof t[i]);
    return t[i];
}
static void enter(ShSheet *sh, const char *cell, const char *text)
{
    ShRange r;
    char why[100] = "";
    if (sh_parse_range(cell, &r) != 0 || sh_enter_why(sh, r.r0, r.c0, text, why, sizeof why) != 0) {
        printf("sheettest: %s <- %s: %s\n", cell, text, why);
        failed++;
    }
}
static int is(const char *a, const char *b2)
{
    if (!strcmp(a, b2))
        return 1;
    printf("sheettest: \"%s\", not \"%s\"\n", a, b2);
    return 0;
}
#define SHOWN(cell, text) is(shown(s, cell), text)
#define INPUT(cell, text) is(input(s, cell), text)
static ShRange range(const char *t)
{
    ShRange r = { 0, 0, 0, 0 };
    sh_parse_range(t, &r);
    return r;
}

/* ---- Functions ----------------------------------------------------------------------- */

/* What a formula gives: "=1+1|2", "'text", "TRUE", "#N/A". */
static const char *const formulas[] = {
    /* operators, and what binds more */
    "1+2*3|7", "(1+2)*3|9", "-2^2|4", "2^3^2|64", "10%|0.1", "5-3-1|1", "8/4/2|1", "1&2|'12", "\"a\"&\"b\"=\"AB\"|TRUE",
    "1=1.0|TRUE", "\"a\"<\"b\"|TRUE", "5<\"5\"|TRUE", "TRUE>\"z\"|TRUE", "1/0|#DIV/0!", "\"x\"+1|#VALUE!", "\"3\"+\"4\"|7",
    "0.1+0.2=0.3|TRUE", "1.1-1-0.1=0|TRUE", "nosuch(1)|#NAME?", "nosuch|#NAME?", "+5|5", "--TRUE|1", "1E3|1000", "50%%|0.005",
    "3<>4|TRUE", "2>=2|TRUE", "\"\"=\"\"|TRUE", "0^0|#NUM!", "Z99=0|TRUE", "Z99=\"\"|TRUE", "Z99|0",
    /* logic */
    "IF(1>2,\"a\",\"b\")|'b", "IF(TRUE,,5)|0", "IF(FALSE,5)|FALSE", "IFERROR(1/0,\"e\")|'e", "IFERROR(7,\"e\")|7", "IFNA(NA(),3)|3",
    "IFNA(1/0,3)|#DIV/0!", "AND(TRUE,1,2)|TRUE", "AND(1,0)|FALSE", "OR(0,0,3)|TRUE", "XOR(1,1,1)|TRUE", "NOT(0)|TRUE",
    "IFS(FALSE,1,TRUE,2)|2", "IFS(FALSE,1)|#N/A", "SWITCH(3,1,\"a\",3,\"c\")|'c", "SWITCH(9,1,\"a\",\"none\")|'none", "CHOOSE(2,\"a\",\"b\")|'b",
    "CHOOSE(3,1,2)|#VALUE!",
    /* mathematics */
    "SUM(1,2,\"3\",TRUE)|7", "SUM({1,2;3,4})|10", "ABS(-3)|3", "INT(-8.9)|-9", "INT(8.9)|8", "TRUNC(-8.9)|-8", "TRUNC(3.14159,2)|3.14",
    "ROUND(2.15,1)|2.2", "ROUND(2.149,1)|2.1", "ROUND(-1.475,2)|-1.48", "ROUND(21.5,-1)|20", "ROUND(626.3,-3)|1000", "ROUND(1.98,-1)|0",
    "ROUND(-50.55,-2)|-100", "ROUND(1.005,2)|1.01", "ROUNDUP(3.2,0)|4", "ROUNDUP(-3.14159,1)|-3.2", "ROUNDUP(31415.92654,-2)|31500",
    "ROUNDDOWN(-3.14159,1)|-3.1", "MROUND(10,3)|9", "MROUND(-10,-3)|-9", "MROUND(5,-2)|#NUM!", "CEILING(2.5,1)|3", "CEILING(-2.5,-2)|-4",
    "CEILING(-2.5,2)|-2", "CEILING(1.5,0.1)|1.5", "CEILING(0.234,0.01)|0.24", "FLOOR(3.7,2)|2", "FLOOR(-2.5,-2)|-2", "FLOOR(2.5,-2)|#NUM!",
    "FLOOR(1.58,0.1)|1.5", "FLOOR(-2.5,2)|-4", "CEILING.MATH(-5.5,2,-1)|-6", "FLOOR.MATH(-5.5,2,-1)|-4",
    "EVEN(1.5)|2", "EVEN(-1)|-2", "EVEN(2)|2", "ODD(1.5)|3", "ODD(2)|3", "ODD(-2)|-3", "ODD(0)|1", "ODD(3)|3",
    "MOD(3,2)|1", "MOD(-3,2)|1", "MOD(3,-2)|-1", "MOD(5,0)|#DIV/0!", "QUOTIENT(-10,3)|-3", "GCD(24,36)|12", "GCD(5,0)|5", "LCM(24,36)|72",
    "POWER(5,2)|25", "POWER(98.6,3.2)|2401077.2220695773", "SQRT(-1)|#NUM!", "SQRT(2)|1.4142135623730951", "EXP(2)|7.38905609893065",
    "LN(86)|4.454347296253507", "LOG(8,2)|3", "LOG(100)|2", "LOG10(1000)|3", "LN(0)|#NUM!", "FACT(5)|120", "FACT(1.9)|1", "FACT(-1)|#NUM!",
    "COMBIN(8,2)|28", "COMBIN(49,6)|13983816", "PERMUT(100,3)|970200", "PI()|3.141592653589793", "SIN(PI()/2)|1", "COS(RADIANS(60))|0.5",
    "TAN(0.785)|0.9992039901050427", "ASIN(-0.5)|-0.5235987755982989", "ATAN2(-1,-1)|-2.356194490192345", "DEGREES(PI())|180",
    "SUMPRODUCT({3,4;8,6;1,9},{2,7;6,7;5,3})|156", "SUMSQ(3,4)|25", "PRODUCT(2,3,4)|24", "SIGN(-7)|-1",
    /* statistics */
    "AVERAGE(10,7,9,27,2)|11", "MEDIAN(1,2,3,4,5,6)|3.5", "MODE({5.6,4,4,3,2,4})|4", "MODE({1,2})|#N/A", "MAX({3,9,2})|9", "MIN()|#VALUE!",
    "STDEV(1345,1301,1368,1322,1310,1370,1318,1350,1303,1299)|27.463915719843495",
    "STDEV.P(1345,1301,1368,1322,1310,1370,1318,1350,1303,1299)|26.054558142482477",
    "VAR(1345,1301,1368,1322,1310,1370,1318,1350,1303,1299)|754.2666666666667",
    "VARP(1345,1301,1368,1322,1310,1370,1318,1350,1303,1299)|678.84",
    "PERCENTILE({1,2,3,4},0.3)|1.9", "QUARTILE({1,2,4,7,8,9,10,12},1)|3.5", "QUARTILE.EXC({6,7,15,36,39,40,41,42,43,47,49},1)|15",
    "QUARTILE.EXC({6,7,15,36,39,40,41,42,43,47,49},3)|43", "LARGE({3,4,5,2,3,4,5,6,4,7},3)|5", "SMALL({3,4,5,2,3,4,6,4,7},4)|4",
    "CORREL({3,2,4,5,6},{9,7,12,15,17})|0.9970544855015815", "COVAR({3,2,4,5,6},{9,7,12,15,17})|5.2",
    "SLOPE({2,3,9,1,8,7,5},{6,5,11,7,5,4,4})|0.3055555555555556", "INTERCEPT({2,3,9,1,8},{6,5,11,7,5})|0.04838709677419",
    "RSQ({2,3,9,1,8,7,5},{6,5,11,7,5,4,4})|0.05795019157088", "FORECAST(30,{6,7,9,15,21},{20,28,31,38,40})|10.60725308642",
    "GEOMEAN(4,5,8,7,11,4,3)|5.47698696965696", "HARMEAN(4,5,8,7,11,4,3)|5.02837596206176", "AVEDEV(4,5,6,7,5,4,3)|1.0204081632653",
    "DEVSQ(4,5,8,7,11,4,3)|48", "NORMDIST(42,40,1.5,TRUE)|0.9087887802741321", "NORM.DIST(42,40,1.5,FALSE)|0.10934004978399575",
    "NORMINV(0.908789,40,1.5)|42.00000200956616", "NORMSINV(0.9)|1.2815515655446008", "NORMSDIST(1.333333)|0.9087887256040952",
    "COUNT(1,\"2\",\"x\")|2", "COUNTA(1,\"\",\"x\")|3",
    /* information */
    "ISBLANK(Z99)|TRUE", "ISNUMBER(\"1\")|FALSE", "ISTEXT(\"1\")|TRUE", "ISERROR(1/0)|TRUE", "ISERR(NA())|FALSE", "ISNA(NA())|TRUE",
    "ISEVEN(-1)|FALSE", "ISODD(5)|TRUE", "TYPE(\"a\")|2", "TYPE({1,2})|64", "ERROR.TYPE(1/0)|2", "N(TRUE)|1", "N(\"x\")|0", "ISREF(A1)|TRUE",
    /* money */
    "PMT(8%/12,10,10000)|-1037.0320893591636", "PMT(8%/12,10,10000,0,1)|-1030.1643271779772", "PMT(6%/12,18*12,0,50000)|-129.0811608679954",
    "FV(6%/12,10,-200,-500,1)|2581.4033740601362", "FV(12%/12,12,-1000)|12682.503013196976", "PV(8%/12,12*20,500)|-59777.14585118777",
    "NPER(12%/12,-100,-1000,10000,1)|59.67386567429457", "NPER(12%/12,-100,-1000)|-9.57859403981315",
    "RATE(4*12,-200,8000)|0.00770147248820207", "NPV(10%,-10000,3000,4200,6800)|1188.4434123352216",
    "IRR({-70000,12000,15000,18000,21000})|-0.021244848273410947", "IRR({-70000,12000,15000,18000,21000,26000})|0.0866309480365316",
    "XNPV(0.09,{-10000,2750,4250,3250,2750},{39448,39508,39751,39859,39904})|2086.647602031535",
    "XIRR({-10000,2750,4250,3250,2750},{39448,39508,39751,39859,39904})|0.37336253351883136",
    "IPMT(10%/12,1,36,8000)|-66.66666666666667", "PPMT(10%/12,1,24,2000)|-75.62318600836667", "CUMIPMT(9%/12,360,125000,13,24,0)|-11135.232130751",
    "CUMPRINC(9%/12,360,125000,13,24,0)|-934.107123420868", "SLN(30000,7500,10)|2250", "SYD(30000,7500,10,1)|4090.909090909091",
    "DDB(2400,300,10,1)|480", "DDB(2400,300,10,10)|22.1225472000003", "DDB(2400,300,3650,1)|1.3150684931506849",
    "EFFECT(0.0525,4)|0.05354266737075819", "NOMINAL(0.053543,4)|0.05250031986775",
    /* text */
    "LEFT(\"Sale Price\",4)|'Sale", "RIGHT(\"Sale Price\",5)|'Price", "RIGHT(\"ab\",5)|'ab", "MID(\"Fluid Flow\",7,20)|'Flow", "MID(\"abc\",5,2)|'",
    "LEN(\"\u00e1rv\u00edz\")|5", "UPPER(\"\u0151r\")|'\u0150R", "LOWER(\"\u00c1RV\u00cdZ\")|'\u00e1rv\u00edz", "PROPER(\"this is a TITLE\")|'This Is A Title",
    "TRIM(\"  a   b \")|'a b", "EXACT(\"word\",\"Word\")|FALSE", "FIND(\"M\",\"Miriam McGovern\")|1", "FIND(\"m\",\"Miriam McGovern\")|6",
    "FIND(\"M\",\"Miriam McGovern\",3)|8", "FIND(\"z\",\"abc\")|#VALUE!", "SEARCH(\"MARGIN\",\"Profit margin\")|8", "SEARCH(\"m?r\",\"Profit margin\")|8",
    "REPLACE(\"abcdefghijk\",6,5,\"*\")|'abcde*k", "REPLACE(2009,3,2,\"10\")|'2010", "SUBSTITUTE(\"Quarter 1, 2011\",\"1\",\"2\",3)|'Quarter 1, 2012",
    "SUBSTITUTE(\"aXbX\",\"X\",\"-\")|'a-b-", "REPT(\"*-\",3)|'*-*-*-", "CONCATENATE(\"a\",1,TRUE)|'a1TRUE", "TEXTJOIN(\", \",TRUE,\"a\",\"\",\"b\")|'a, b",
    "TEXTJOIN(\",\",FALSE,\"a\",\"\",\"b\")|'a,,b", "TEXT(1234.567,\"#,##0.00\")|'1,234.57", "TEXT(0.285,\"0.0%\")|'28.5%",
    "TEXT(39448,\"yyyy-mm-dd\")|'2008-01-01", "TEXT(4.34,\"# ?/?\")|'4 1/3", "TEXT(12200000,\"0.00E+00\")|'1.22E+07", "FIXED(1234.567,1)|'1,234.6",
    "FIXED(1234.567,-1,TRUE)|'1230", "FIXED(-1234.567)|'-1,234.57", "VALUE(\"$1,000\")|1000", "VALUE(\"x\")|#VALUE!", "NUMBERVALUE(\"2.500,27\",\",\",\".\")|2500.27",
    "CHAR(65)|'A", "CODE(\"A\")|65", "UNICHAR(8364)|'\u20ac", "UNICODE(\"\u20ac\")|8364", "T(5)|'", "LEN(REPT(\"ab\",500))|1000",
    /* dates */
    "DATE(2008,1,1)|39448", "DATE(2027,14,2)|46785", "DATE(2008,1,-15)|39432", "YEAR(46388)|2027", "MONTH(46386)|12", "DAY(46386)|30",
    "TIME(12,0,0)|0.5", "TIME(16,48,10)|0.7001157407407407", "HOUR(0.75)|18", "MINUTE(0.78125)|45", "SECOND(0.70011574)|10",
    "WEEKDAY(DATE(2008,2,14))|5", "WEEKDAY(DATE(2008,2,14),2)|4", "WEEKDAY(DATE(2008,2,14),3)|3", "WEEKNUM(DATE(2012,3,9))|10",
    "WEEKNUM(DATE(2012,3,9),2)|11", "ISOWEEKNUM(DATE(2012,3,9))|10", "ISOWEEKNUM(DATE(2027,1,1))|53", "DAYS(DATE(2021,3,15),DATE(2021,2,1))|42",
    "DAYS360(DATE(2011,1,30),DATE(2011,2,1))|1", "DAYS360(DATE(2011,1,1),DATE(2011,12,31))|360", "DATEDIF(DATE(2001,6,1),DATE(2002,8,15),\"D\")|440",
    "DATEDIF(DATE(2001,6,1),DATE(2002,8,15),\"YD\")|75", "DATEDIF(DATE(2001,1,31),DATE(2003,1,30),\"Y\")|1", "YEARFRAC(DATE(2012,1,1),DATE(2012,7,30))|0.5805555555555556",
    "YEARFRAC(DATE(2012,1,1),DATE(2012,7,30),1)|0.5765027322404371", "YEARFRAC(DATE(2012,1,1),DATE(2012,7,30),3)|0.5780821917808219",
    "EDATE(DATE(2011,1,15),1)=DATE(2011,2,15)|TRUE", "EDATE(DATE(2024,1,31),1)|45351", "EOMONTH(DATE(2011,1,1),1)=DATE(2011,2,28)|TRUE",
    "EOMONTH(DATE(2011,1,1),-3)=DATE(2010,10,31)|TRUE", "NETWORKDAYS(DATE(2012,10,1),DATE(2013,3,1))|110",
    "NETWORKDAYS(DATE(2012,10,1),DATE(2013,3,1),{41235,41247,41295})|107", "WORKDAY(DATE(2008,10,1),151)=DATE(2009,4,30)|TRUE",
    "WORKDAY(DATE(2008,10,1),151,{39778,39786,39834})=DATE(2009,5,5)|TRUE", "DATEVALUE(\"2027-01-01\")|46388", "TIMEVALUE(\"6:00\")|0.25",
    /* looking up */
    "MATCH(2,{1,2,3},0)|2", "MATCH(39,{25,38,40,41},1)|2", "MATCH(40,{25,38,40,41})|3", "MATCH(39,{41,40,38},-1)|2", "MATCH(5,{1,2},0)|#N/A",
    "MATCH(\"b*\",{\"abc\",\"bcd\"},0)|2", "LOOKUP(4.19,{4.14,4.19,5.17},{\"red\",\"orange\",\"yellow\"})|'orange", "LOOKUP(0,{1,2})|#N/A",
    "VLOOKUP(2,{1,\"a\";2,\"b\";3,\"c\"},2,FALSE)|'b", "VLOOKUP(2.5,{1,\"a\";2,\"b\";3,\"c\"},2)|'b", "VLOOKUP(9,{1,2},3)|#REF!", "HLOOKUP(\"y\",{\"x\",\"y\";1,2},2,0)|2",
    "INDEX({1,2;3,4},2,1)|3", "INDEX({1,2;3,4},0,2)|2", "SUM(INDEX({1,2;3,4},0,2))|6", "INDEX({5,6,7},2)|6", "INDEX({1,2},1,5)|#REF!",
    "XLOOKUP(\"b\",{\"a\",\"b\"},{1,2})|2", "XLOOKUP(\"z\",{\"a\",\"b\"},{1,2},\"none\")|'none", "XLOOKUP(25,{10,20,30},{1,2,3},,-1)|2", "XLOOKUP(25,{10,20,30},{1,2,3},,1)|3",
    "XMATCH(1,{1,2,1},0,-1)|3", "ADDRESS(2,3)|'$C$2", "ADDRESS(2,3,2)|'C$2", "ADDRESS(2,3,4)|'C2", "ROW(B7)|7", "COLUMN(C1)|3", "ROWS(A1:B9)|9", "COLUMNS(A:C)|3",
    "INDIRECT(\"A\"&1)=A1|TRUE", "SUM(OFFSET(A1,0,0,2,2))=SUM(A1:B2)|TRUE", "SUM(TRANSPOSE({1,2,3}))|6",
    /* value by value */
    "SUM(LEN({\"a\",\"bcd\"}))|4", "SUMPRODUCT(--({1,2,3}>1))|2", "SUM({1,2,3}*{4;5})|54", "SUMPRODUCT(({\"a\",\"b\",\"a\"}=\"a\")*{1,2,3})|4", "MAX(IF({1,0,1},{5,9,7}))|7",
};

static int agrees(ShValue v, const char *want)
{
    char *end;
    if (*want == '\'')
        return v.type == SH_TEXT && !strcmp(v.text, want + 1);
    if (*want == '#')
        return v.type == SH_ERROR && !strcmp(sh_error_name(v.error), want);
    if (!strcmp(want, "TRUE") || !strcmp(want, "FALSE"))
        return v.type == SH_BOOL && (v.number != 0) == (*want == 'T');
    double d = strtod(want, &end);
    return v.type == SH_NUMBER && fabs(v.number - d) <= 1e-11 * (1 + fabs(d));
}

static void functions(void)
{
    char f[600], t[SH_SHOWN];
    int bad = 0, n = (int)(sizeof formulas / sizeof *formulas), known = 0;
    for (int i = 0; i < n; i++) {
        const char *bar = strrchr(formulas[i], '|');
        snprintf(f, sizeof f, "=%.*s", (int)(bar - formulas[i]), formulas[i]);
        char why[100] = "";
        if (sh_enter_why(s, 60, 5, f, why, sizeof why) != 0) {
            /* (too few arguments may be refused as it is typed) */
            printf("sheettest: %s: %s\n", f, why);
            bad += *bar != '|' || strcmp(bar + 1, "#VALUE!") != 0;
            continue;
        }
        if (!agrees(sh_value(s, 60, 5), bar + 1)) {
            sh_shown(s, 60, 5, t, sizeof t, NULL);
            printf("sheettest: %s is %s, not %s\n", f, t, bar + 1);
            bad++;
        }
    }
    sh_enter(s, 60, 5, "");
    while (sh_function(known, NULL, NULL))
        known++;
    printf("sheettest: %d formulas, %d functions\n", n, known);
    check(!bad, "functions and operators");
}

/* ---- Cells ------------------------------------------------------------------------------ */

static void cells(void)
{
    enter(s, "A1", "12");
    enter(s, "A2", "=A1*2");
    enter(s, "A3", "=SUM(A1:A2)");
    int ok = SHOWN("A2", "24") && SHOWN("A3", "36");
    enter(s, "A1", "10");
    ok = ok && SHOWN("A3", "30") && INPUT("A3", "=SUM(A1:A2)");
    check(ok, "what depends on a cell follows it");

    enter(s, "B1", "=B2");
    enter(s, "B2", "=B3+1");
    enter(s, "B3", "=B1");
    ok = sh_value(s, 0, 1).error == SH_ERR_CIRC && sh_value(s, 2, 1).error == SH_ERR_CIRC;
    enter(s, "B3", "5");
    check(ok && SHOWN("B1", "6"), "a circle is an error until it is opened");

    enter(s, "C1", "007");
    enter(s, "C2", "'007");
    enter(s, "C3", "50%");
    enter(s, "C4", "$1,234.50");
    enter(s, "C5", "2027-03-15");
    enter(s, "C6", "13:45");
    enter(s, "C7", "true");
    enter(s, "C8", "1,5");
    check(SHOWN("C1", "7") && SHOWN("C2", "007") && INPUT("C2", "'007") && SHOWN("C3", "50%") && SHOWN("C4", "$1,234.50") &&
              fabs(sh_value(s, 4, 2).number - sh_date(2027, 3, 15)) < 1e-9 && SHOWN("C6", "13:45") && SHOWN("C7", "TRUE") &&
              sh_value(s, 7, 2).type == SH_TEXT,
          "typed: numbers, text, percent, money, dates");

    char why[100] = "";
    ok = sh_enter_why(s, 0, 3, "=1+", why, sizeof why) == -1 && *why && sh_value(s, 0, 3).type == SH_EMPTY;
    ok = ok && sh_enter(s, 0, 3, "=SUM(1,2") == -1 && sh_enter(s, 0, 3, "=)") == -1;
    check(ok, "a formula that is none is refused");
    sh_clear(s, range("A1:Z99"), SH_ALL);

    /* Three other languages: the same book. */
    enter(s, "A1", "1234.5");
    enter(s, "A2", "=ROUND(A1,0)+1.5");
    sh_set_locale(b, "hu_HU.UTF-8");
    ok = INPUT("A1", "1234,5") && INPUT("A2", "=ROUND(A1;0)+1,5") && sh_separator(b) == ';';
    enter(s, "A3", "=SUM(1,5;2)");
    enter(s, "A4", "2027.03.15.");
    enter(s, "A5", "1 234,5");
    ok = ok && SHOWN("A3", "3,5") && sh_value(s, 3, 0).number == sh_date(2027, 3, 15) && sh_value(s, 4, 0).number == 1234.5;
    check(ok, "Hungarian");
    sh_set_locale(b, "de");
    enter(s, "A6", "15.3.2027");
    enter(s, "A7", "1.234,5");
    ok = sh_value(s, 5, 0).number == sh_date(2027, 3, 15) && sh_value(s, 6, 0).number == 1234.5;
    sh_set_locale(b, "fr");
    enter(s, "A8", "15/03/2027");
    check(ok && sh_value(s, 7, 0).number == sh_date(2027, 3, 15), "German, French");
    sh_set_locale(b, "en");
    sh_clear(s, range("A1:Z99"), SH_ALL);
}

static void formats(void)
{
    static const struct { double v; const char *format, *shown; } f[] = {
        { 1234567.891, "#,##0.00", "1,234,567.89" }, { 0.5, "0%", "50%" }, { -5, "0;(0)", "(5)" }, { 0, "0;-0;\"zero\"", "zero" },
        { 1234567, "0.0,,\"M\"", "1.2M" }, { 5, "000", "005" }, { 0.125, "# ?/?", "1/8" }, { 39448.5, "yyyy-mm-dd hh:mm", "2008-01-01 12:00" },
        { 39448.75, "h:mm AM/PM", "6:00 PM" }, { 39448, "dddd, mmmm d, yyyy", "Tuesday, January 1, 2008" }, { 1.5, "[h]:mm", "36:00" },
        { 12345.678, "0.00E+00", "1.23E+04" }, { 1e21, "General", "1E+21" }, { 0.1 + 0.2, "General", "0.3" }, { 100, "General", "100" },
        { -0.001, "0.00", "0.00" }, { 12, "0.0\" kg\"", "12.0 kg" }, { 3, "[>2]\"many\";\"few\"", "many" }, { 1.005, "0.00", "1.01" },
        { 1.0 / 3, "General", "0.333333333" }, { 45, "mm:ss", "00:00" }, { 8, "@", "8" },
    };
    char t[SH_SHOWN];
    int bad = 0;
    for (size_t i = 0; i < sizeof f / sizeof *f; i++) {
        sh_format(b, f[i].v, f[i].format, t, sizeof t, NULL);
        /* (how many digits General gives is ours to choose) */
        if (i == 19 ? strncmp(t, "0.33333333", 10) != 0 : strcmp(t, f[i].shown) != 0) {
            printf("sheettest: %.10g as %s is \"%s\", not \"%s\"\n", f[i].v, f[i].format, t, f[i].shown);
            bad++;
        }
    }
    long color = 0;
    sh_format(b, -5, "0;[Red]-0", t, sizeof t, &color);
    check(!bad && color == 0xFF0000 && !strcmp(t, "-5"), "formats");
    check(!sh_format_dates("#,##0.00;[Red]-#,##0.00") && !sh_format_dates("") && !sh_format_dates("0\" days\"") && sh_format_dates("yyyy-mm-dd") == SH_DAYS &&
              sh_format_dates("[h]:mm") == SH_CLOCK && sh_format_dates("d mmm hh:mm") == (SH_DAYS | SH_CLOCK) && sh_format_dates("mmm") == SH_DAYS,
          "which formats are dates");
}

/* ---- Editing ----------------------------------------------------------------------------------- */

static void bold(void *data, ShStyle *st) { (void)data; st->bold = 1; }

static void editing(void)
{
    for (int i = 0; i < 5; i++) {
        sh_set_number(s, i, 0, (i + 1) * 10);
        char f[40];
        snprintf(f, sizeof f, "=A%d*2", i + 1);
        sh_enter(s, i, 1, f);
    }
    enter(s, "C1", "=SUM(A1:A5)");
    enter(s, "C2", "=$A$3");
    enter(s, "C3", "=SUM(A:A)");
    sh_merge(s, range("E3:F4"));
    sh_restyle(s, range("A3:B3"), bold, NULL);

    sh_insert_rows(s, 2, 2);
    int ok = INPUT("C1", "=SUM(A1:A7)") && INPUT("C2", "=$A$5") && INPUT("B5", "=A5*2") && INPUT("C5", "=SUM(A:A)") && SHOWN("C1", "150") &&
             sh_style(s, 4, 0)->bold && !sh_style(s, 2, 0)->bold;
    ShRange m;
    ok = ok && sh_merge_at(s, 0, &m) == 0 && m.r0 == 4 && m.r1 == 5;
    sh_undo(b);
    check(ok && INPUT("C1", "=SUM(A1:A5)") && INPUT("C2", "=$A$3") && sh_style(s, 2, 0)->bold, "rows put in, and undone");

    sh_delete_rows(s, 2, 1);
    ok = INPUT("C1", "=SUM(A1:A4)") && INPUT("C2", "=#REF!") && SHOWN("C1", "120") && SHOWN("C2", "#REF!") && INPUT("B3", "=A3*2") && SHOWN("B3", "80");
    sh_undo(b);
    ok = ok && INPUT("C2", "=$A$3") && SHOWN("C2", "30") && SHOWN("C1", "150") && sh_style(s, 2, 0)->bold && sh_merge_at(s, 0, &m) == 0 && m.r1 == 3;
    sh_redo(b);
    ok = ok && SHOWN("C1", "120") && SHOWN("C2", "#REF!");
    sh_undo(b);
    check(ok && SHOWN("B3", "60"), "a row deleted, undone, redone");

    sh_insert_cols(s, 0, 1);
    ok = INPUT("D1", "=SUM(B1:B5)") && INPUT("C1", "=B1*2");
    sh_delete_cols(s, 0, 1);
    ok = ok && INPUT("C1", "=SUM(A1:A5)") && SHOWN("B5", "100");
    sh_delete_cols(s, 0, 1);
    ok = ok && SHOWN("A1", "#REF!") && INPUT("A1", "=#REF!*2");
    sh_undo(b);
    check(ok && SHOWN("B1", "20") && SHOWN("C3", "150"), "columns in and out");

    ShClip *c = sh_copy(s, range("B1:B2"));
    sh_paste(s, 0, 3, &(ShRange){ 0, 3, 3, 3 }, c, 0, SH_ALL);
    ok = INPUT("D1", "=C1*2") && INPUT("D4", "=C4*2");
    sh_paste(s, 0, 7, NULL, c, 1, SH_ALL);
    sh_clip_free(c);
    ok = ok && INPUT("H2", "40");
    sh_undo(b);
    sh_undo(b);
    check(ok && SHOWN("D1", "") && SHOWN("H2", ""), "copied over a range; as values");

    ok = sh_move(s, range("A1:A5"), s, 10, 4) == 0 && INPUT("B1", "=E11*2") && INPUT("C1", "=SUM(E11:E15)") && SHOWN("C1", "150") && SHOWN("A1", "");
    ShSheet *other = sh_sheet_add(b, -1, "Other one");
    ok = ok && sh_move(s, range("E11:E15"), other, 0, 0) == 0 && INPUT("C1", "=SUM('Other one'!A1:A5)") && SHOWN("C1", "150");
    ok = ok && sh_move(s, range("B1"), other, 0, 1) == 0 && !strcmp(input(other, "B1"), "='Other one'!A1*2");
    if (!ok)
        printf("sheettest: B1 %s, C1 %s, other B1 %s\n", input(s, "B1"), input(s, "C1"), input(other, "B1"));
    sh_sheet_rename(other, "Data");
    ok = ok && INPUT("C1", "=SUM(Data!A1:A5)");
    sh_sheet_remove(other);
    ok = ok && SHOWN("C1", "#REF!");
    sh_undo(b);
    ok = ok && sh_sheets(b) == 2 && SHOWN("C1", "150") && INPUT("C1", "=SUM(Data!A1:A5)");
    sh_redo(b);
    check(ok && sh_sheets(b) == 1 && SHOWN("C1", "#REF!"), "moved, also to another sheet; that renamed and removed");
}

static void series_and_sorting(void)
{
    sh_clear(s, (ShRange){ 0, 0, SH_ROWS - 1, SH_COLS - 1 }, SH_ALL);
    enter(s, "A1", "1");
    enter(s, "A2", "3");
    sh_fill(s, range("A1:A2"), range("A1:A6"));
    enter(s, "B1", "Item 08");
    sh_fill(s, range("B1"), range("B1:B4"));
    enter(s, "C1", "monday");
    enter(s, "D1", "Nov");
    sh_fill(s, range("C1:D1"), range("C1:D9"));
    enter(s, "E1", "=A1*2");
    sh_fill(s, range("E1"), range("E1:E3"));
    enter(s, "F1", "2027-01-31");
    enter(s, "F2", "2027-02-28");
    enter(s, "G1", "2027-01-31");
    sh_fill(s, range("G1"), range("G1:G3"));
    enter(s, "H1", "0.1");
    enter(s, "H2", "0.2");
    sh_fill(s, range("H1:H2"), range("H1:H4"));
    enter(s, "D12", "5");
    enter(s, "E12", "4");
    sh_fill(s, range("D12:E12"), range("A12:E12"));
    enter(s, "I1", "2027-01-15");
    enter(s, "I2", "2027-02-15");
    sh_fill(s, range("I1:I2"), range("I1:I4"));
    check(SHOWN("A6", "11") && SHOWN("B4", "Item 11") && SHOWN("C2", "tuesday") && SHOWN("C8", "monday") && SHOWN("D3", "Jan") && INPUT("E3", "=A3*2") &&
              sh_value(s, 2, 6).number == sh_date(2027, 2, 2) && INPUT("H3", "0.3") && SHOWN("A12", "8") && sh_value(s, 3, 8).number == sh_date(2027, 4, 15),
          "series: numbers, dates, months, days, formulas, backwards");

    sh_clear(s, (ShRange){ 0, 0, SH_ROWS - 1, SH_COLS - 1 }, SH_ALL);
    static const char *const rows[] = { "Name\tAge\tTwice", "Zo\u00e9\t31\t=B2*2", "\u00c1d\u00e1m\t25\t=B3*2", "bob\t31\t=B4*2", "Cid\t\t=B5*2", "\"two\nlines\"\t7\t=B6*2" };
    char text[400] = "";
    for (int i = 0; i < 6; i++)
        strcat(strcat(text, rows[i]), "\n");
    ShRange r;
    sh_paste_text(s, 0, 0, text, &r);
    int ok = r.r1 == 5 && r.c1 == 2 && SHOWN("A6", "two\nlines");
    sh_sort(s, r, (int[]){ 1, 0 }, (int[]){ 1, 0 }, 2, 1);
    ok = ok && SHOWN("A1", "Name") && SHOWN("A2", "bob") && SHOWN("A3", "Zo\u00e9") && SHOWN("A4", "\u00c1d\u00e1m") && SHOWN("A6", "Cid") && INPUT("C2", "=B2*2") &&
         SHOWN("C4", "50");
    char *back = sh_copy_text(s, range("A4:C5"));
    ok = ok && back && is(back, "\u00c1d\u00e1m\t25\t50\n\"two\nlines\"\t7\t14");
    free(back);
    check(ok, "text pasted, sorted by two columns, copied as text");

    int row = 0, col = 0;
    ok = sh_find(s, "\u00c1D\u00c1M", 0, &row, &col) == 0 && row == 3 && col == 0;
    ok = ok && sh_find(s, "31", SH_FIND_WHOLE, &row, &col) == 0 && row == 1 && col == 1;        /* from the start again */
    ok = ok && sh_find(s, "31", SH_FIND_WHOLE | SH_FIND_BACK, &row, &col) == 0 && row == 2;
    ok = ok && sh_find(s, "nothing", 0, &row, &col) == -1 && sh_find(s, "=b4", SH_FIND_FORMULAS, &row, &col) == 0 && row == 3 && col == 2;
    ok = ok && sh_replace(s, 3, 2, "B4", "A9+B4", 0) == 1 && INPUT("C4", "=A9+B4*2");
    check(ok, "find and replace");

    unsigned long was = sh_serial(b);
    enter(s, "K1", "=rate_*100");
    ok = sh_name_set(b, NULL, "rate_", "=Sheet1!$B$2/100") == 0 && SHOWN("K1", "31") && sh_name_set(b, NULL, "A1", "=1") == -1;
    sh_insert_rows(s, 0, 1);
    const char *name;
    char mean[80];
    ok = ok && sh_name_get(b, 0, &name, NULL, mean, sizeof mean) == 0 && !strcmp(name, "rate_") && is(mean, "Sheet1!$B$3/100") && SHOWN("K2", "31");
    sh_name_set(b, NULL, "rate_", NULL);
    check(ok && SHOWN("K2", "#NAME?") && sh_serial(b) != was, "names");
}

static void csv(void)
{
    static const char path[] = "/tmp/sheettest.csv";
    char why[100] = "";
    FILE *f = fopen(path, "wb");
    if (f) {
        fputs("N\xE9v;\xC1r;D\xE1tum;K\xF3""d\r\n\"Kiss; \"\"P\xE9ter\"\"\";1 234,50;2027.03.15.;007\r\nK\xF5rte;12,5%;;+3612345\r\n", f);
        fclose(f);
    }
    ShBook *c = sh_read_csv(path, "hu", 0, 1, why, sizeof why);
    int ok = c != NULL;
    if (c) {
        ShSheet *t = sh_sheet(c, 0);
        ok = is(shown(t, "A1"), "N\u00e9v") && is(shown(t, "A2"), "Kiss; \"P\u00e9ter\"") && sh_value(t, 1, 1).number == 1234.5 &&
             sh_value(t, 1, 2).number == sh_date(2027, 3, 15) && is(shown(t, "D2"), "007") && is(shown(t, "A3"), "K\u0151rte") &&
             sh_value(t, 2, 1).number == 0.125 && is(shown(t, "D3"), "+3612345") && !sh_can_undo(c);
        ok = ok && sh_write_csv(t, path, 0) == 0;
        sh_free(c);
        c = sh_read_csv(path, "hu", 0, 1, why, sizeof why);
        ok = ok && c && is(shown(sh_sheet(c, 0), "A2"), "Kiss; \"P\u00e9ter\"") && sh_value(sh_sheet(c, 0), 1, 1).number == 1234.5;
        sh_free(c);
    } else {
        printf("sheettest: %s\n", why);
    }
    unlink(path);
    ok = ok && !sh_read_csv("/nosuch", "en", 0, 1, why, sizeof why) && *why;
    check(ok, "CSV: Windows-1250, semicolons, quotes; written and read again");
}

/* ---- Big ones ------------------------------------------------------------------------------------- */

static double seconds(void)
{
    struct timespec t;
    clock_gettime(CLOCK_MONOTONIC, &t);
    return (double)t.tv_sec + (double)t.tv_nsec / 1e9;
}

static void big(void)
{
    enum { N = 20000 };
    ShBook *k = sh_new();
    ShSheet *t = sh_sheet(k, 0);
    char f[80];
    double from = seconds();
    sh_begin(k);
    sh_set_number(t, 0, 0, 1);
    for (int i = 1; i < N; i++) {       /* each needs the one above: a chain */
        snprintf(f, sizeof f, "=A%d+1", i);
        sh_enter(t, i, 0, f);
        snprintf(f, sizeof f, "=SUM(A$1:A%d)", i > 100 ? 100 : i);
        sh_enter(t, i, 1, f);
    }
    sh_enter(t, 0, 2, "=SUM(A:A)");
    sh_end(k);
    double made = seconds();
    int ok = sh_value(t, N - 1, 0).number == N && sh_value(t, 0, 2).number == (double)N * (N + 1) / 2;
    sh_set_number(t, 0, 0, 101);
    double again = seconds();
    ok = ok && sh_value(t, N - 1, 0).number == N + 100;
    sh_undo(k);
    ok = ok && sh_value(t, N - 1, 0).number == N;
    sh_undo(k);
    ok = ok && sh_value(t, N - 1, 0).type == SH_EMPTY;
    sh_free(k);
    printf("sheettest: %d formulas made in %.2f s, all recalculated in %.3f s\n", 2 * N, made - from, again - made);
    check(ok, "a chain of 20000 cells, changed and undone");

    /* Brackets without end must be refused, not end us. */
    char *deep = malloc(200010);
    memset(deep, '(', 200000);
    strcpy(deep + 200000, "1");
    *deep = '=';
    ok = sh_enter(s, 70, 0, deep) == -1;
    memset(deep, '-', 200000);
    *deep = '=';
    ok = ok && (sh_enter(s, 70, 0, deep) == -1 || sh_value(s, 70, 0).type == SH_NUMBER);
    free(deep);
    char *sum = malloc(10000);
    strcpy(sum, "=0");
    for (int i = 0; i < 1400; i++)
        strcpy(sum + 2 + i * 5, "+0001");
    ok = ok && sh_enter(s, 71, 0, sum) == 0 && sh_value(s, 71, 0).number == 1400;
    free(sum);
    check(ok, "endless brackets are refused, a sum of 1400 is not");
}

/* ---- XLSX and ODS -------------------------------------------------------------------- */

/* All of a book as text: what is not in the file is not in here. */
static void dump(const ShBook *k, FILE *o)
{
    const char *font;
    double size, w, h;
    sh_book_font(k, &font, &size);
    fprintf(o, "font %s %g\n", font, size);
    for (int i = 0; i < sh_sheets(k); i++) {
        ShSheet *t = sh_sheet(k, i);
        int rows, cols, a, c;
        ShRange r;
        ShPage p;
        sh_used(t, &rows, &cols);
        sh_frozen(t, &a, &c);
        sh_default_size(t, &w, &h);
        fprintf(o, "sheet '%s' hidden %d grid %d frozen %d %d\n", sh_sheet_name(t), sh_hidden(t), sh_gridlines(t), a, c);
        if (sh_filter(t, &r))
            fprintf(o, "filter %d,%d-%d,%d\n", r.r0, r.c0, r.r1, r.c1);
        sh_page(t, &p);
        fprintf(o, "page %.0fx%.0f %d margins %.0f %.0f %.0f %.0f scale %.2f fit %d %d show %d %d %d titles %d-%d head '%s' foot '%s'\n", p.width, p.height, p.landscape,
                p.left, p.right, p.top, p.bottom, p.scale, p.fit_width, p.fit_height, p.gridlines, p.headings, p.center, p.title0, p.title1, p.header, p.footer);
        for (int j = 0; sh_merge_at(t, j, &r) == 0; j++)
            fprintf(o, "merged %d,%d-%d,%d\n", r.r0, r.c0, r.r1, r.c1);
        for (int j = 0; j < 40; j++)
            fprintf(o, "%s%.0f", j ? " " : "widths ", sh_col_width(t, j));
        for (int j = 0; j < 40; j++)
            fprintf(o, "%s%.0f", j ? " " : "\nheights ", sh_row_height(t, j));
        fputc('\n', o);
        for (int y = 0; y < (rows < 60 ? 60 : rows); y++)
            for (int x = 0; x < (cols < 30 ? 30 : cols); x++) {
                static char in[40000], out[SH_SHOWN];
                long color = -1;
                const ShStyle *st = sh_style(t, y, x);
                ShStyle none;
                sh_style_init(&none);
                sh_input(t, y, x, in, sizeof in);
                sh_shown(t, y, x, out, sizeof out, &color);
                if (!*in && !memcmp(st, &none, sizeof none))
                    continue;
                fprintf(o, "%d,%d type %d '%s' shown '%s' color %ld", y, x, sh_value(t, y, x).type, in, out, color);
                fprintf(o, " '%s' %g %d%d%d%d %ld %ld %d%d%d%d%d", st->font, st->size, st->bold, st->italic, st->underline, st->strike, st->color, st->fill,
                        st->align, st->valign, st->wrap, st->indent, st->unlocked);
                for (int j = 0; j < 4; j++)
                    if (st->border[j].line)
                        fprintf(o, " b%d:%d:%06x", j, st->border[j].line, (unsigned)st->border[j].color);
                fprintf(o, "%s%s\n", *st->format ? " as " : "", st->format);
            }
        ShChart g;
        for (int j = 0; sh_chart(t, j, &g) == 0; j++) {
            fprintf(o, "chart %d %d at %d,%d+%.0f,%.0f %.0fx%.0f '%s' '%s' '%s' legend %d\n", g.type, g.stacked, g.row, g.col, g.dx, g.dy, g.width, g.height, g.title, g.xtitle, g.ytitle, g.legend);
            for (int q = 0; q < g.n; q++)
                fprintf(o, "  %s | %s | %s | %ld\n", g.series[q].name, g.series[q].values, g.series[q].labels, g.series[q].color);
        }
    }
    const char *name;
    ShSheet *own;
    char text[500];
    for (int i = 0; sh_name_get(k, i, &name, &own, text, sizeof text) == 0; i++)
        fprintf(o, "name %s of %s = %s\n", name, own ? sh_sheet_name(own) : "all", text);
}

static char *dumped(const ShBook *k)
{
    char *p = NULL;
    size_t n = 0;
    FILE *o = open_memstream(&p, &n);
    if (!o || !k)
        return strdup("nothing");
    dump(k, o);
    fclose(o);
    return p;
}

/* The first lines that differ. */
static int equal(const char *a, const char *z, const char *what)
{
    int shown = 0;
    while (*a || *z) {
        size_t n = strcspn(a, "\n"), m = strcspn(z, "\n");
        if (n != m || memcmp(a, z, n)) {
            if (shown++ < 4)
                printf("sheettest: %s\n    was %.*s\n    is  %.*s\n", what, (int)(n < 400 ? n : 400), a, (int)(m < 400 ? m : 400), z);
        }
        a += n + (a[n] != 0);
        z += m + (z[m] != 0);
    }
    return !shown;
}

static void change_all(void *data, ShStyle *st)
{
    int i = *(int *)data;
    static const char *const formats[] = {
        "0", "0.00", "#,##0", "#,##0.00", "0%", "0.0%", "0.00E+00", "yyyy-mm-dd", "yyyy-mm-dd hh:mm:ss", "[h]:mm:ss", "h:mm AM/PM", "d mmmm yyyy", "dddd",
        "[$\xE2\x82\xAC]#,##0.00", "#,##0 [$Ft]", "0.00;[Red]-0.00", "0;-0;\"none\"", "[>=100]\"many\";0", "# ?/?", "@", "0.0#", "\"about \"0\" pieces\"", "mm:ss.0", "0,", "yy. m. d."
    };
    if (i < 25) snprintf(st->format, sizeof st->format, "%s", formats[i]);
    else if (i == 25) st->bold = st->underline = 1, st->color = 0x336699;
    else if (i == 26) st->italic = st->strike = 1, st->fill = 0xFFEE99;
    else if (i == 27) strcpy(st->font, "Liberation Serif"), st->size = 18;
    else if (i == 28) st->align = SH_ALIGN_CENTER, st->valign = SH_VALIGN_MIDDLE, st->wrap = 1;
    else if (i == 29) st->align = SH_ALIGN_LEFT, st->indent = 3, st->valign = SH_VALIGN_TOP;
    else if (i < 36) {
        st->border[SH_TOP].line = st->border[SH_LEFT].line = (uint8_t)(i - 29);
        st->border[SH_TOP].color = 0x00FF00;
    }
}

static ShBook *everything(void)
{
    static const char *const typed[][2] = {
        { "A1", "Name" }, { "B1", "First" }, { "C1", "Second" }, { "A2", "Ann" }, { "A3", "Bob & <Co>" }, { "A4", "\xC3\x81rv\xC3\xADzt\xC5\xB1r\xC5\x91" }, { "A5", "  two  spaces " }, { "A6", "line\nbreak" },
        { "B2", "12.5" }, { "B3", "-7" }, { "B4", "1e-9" }, { "B5", "0.1" }, { "C2", "3" }, { "C3", "5" }, { "C4", "8" }, { "C5", "123456789012" },
        { "D1", "=SUM(B2:C5)" }, { "D2", "=IF(B2>$C$2,\"big\",\"small\")" }, { "D3", "='My sheet'!A1*2" }, { "D4", "=1/0" }, { "D5", "=B2:B5*2" }, { "D6", "=A3&\" \"\"q\"\"\"" },
        { "E1", "TRUE" }, { "E2", "=NOT(E1)" }, { "E3", "=Rate*100" }, { "E4", "'007" }, { "E5", "=SUM(B:B)" }, { "E6", "=IFERROR(VLOOKUP(\"Bob*\",A2:C5,3,FALSE),\"-\")" },
        { "F1", "{=SUM(B2:B5*C2:C5)}" }, { "F2", "=XLOOKUP(\"Ann\",A2:A5,C2:C5)" }, { "F3", "=NA()" }, { "F4", "=STDEV.S(C2:C4)" }, { "F5", "=-2^2+50%" }, { "F6", "=SUM({1,2;3,4})" },
    };
    ShBook *k = sh_new();
    ShSheet *t = sh_sheet(k, 0), *u = sh_sheet_add(k, -1, "My sheet"), *v = sh_sheet_add(k, -1, "It's");
    sh_set_book_font(k, "Liberation Sans", 11);
    sh_set_number(u, 0, 0, 21);
    sh_name_set(k, NULL, "Rate", "=0.27");
    sh_name_set(k, NULL, "Table", "='My sheet'!$A$1:$B$4");
    for (size_t i = 0; i < sizeof typed / sizeof *typed; i++) {
        ShRange r = range(typed[i][0]);
        if (sh_enter(t, r.r0, r.c0, typed[i][1]) != 0)
            printf("sheettest: refused: %s\n", typed[i][1]);
    }
    for (int i = 0; i < 36; i++) {
        sh_set_number(u, i + 2, 1, i == 19 ? 12.25 : 46391.520833333336);
        sh_set_number(u, i + 2, 2, -1234.5);
        ShRange r = { i + 2, 1, i + 2, 2 };
        if (i >= 7 && i <= 12)
            sh_set_number(u, i + 2, 2, 0.75);
        if (i == 19)
            sh_set_text(u, i + 2, 2, "text");
        sh_restyle(u, r, change_all, &i);
    }
    int i = 26;
    sh_restyle(v, range("C:C"), change_all, &i);
    i = 25;
    sh_restyle(v, range("4:4"), change_all, &i);
    sh_restyle(v, range("H9:J9"), change_all, &i);
    sh_set_text(v, 11, 3, "=no formula");
    sh_merge(v, range("A1:C2"));
    sh_merge(v, range("E6:E9"));
    sh_set_text(v, 0, 0, "across");
    sh_enter(v, 5, 4, "='It''s'!A1");
    sh_set_col_width(t, 0, 0, 120);
    sh_set_col_width(t, 6, 8, 30);
    sh_set_col_width(t, 9, 9, -1);
    sh_set_row_height(t, 1, 1, 33);
    sh_set_row_height(t, 7, 9, -1);
    sh_freeze(t, 1, 2);
    sh_freeze(v, 0, 1);
    ShRange f = range("A1:C6");
    sh_set_filter(t, &f);
    sh_set_gridlines(u, 0);
    ShPage p;
    sh_page(t, &p);
    p.landscape = p.gridlines = p.headings = p.center = 1;
    p.left = 36;
    p.title0 = p.title1 = 0;
    p.fit_width = 1;
    strcpy(p.header, "&L&F&CR&&D <1>&R&D");
    strcpy(p.footer, "&CPage &P of &N");
    sh_set_page(t, &p);
    sh_page(u, &p);
    p.scale = 0.8;
    sh_set_page(u, &p);
    for (int type = SH_COLUMNS_CHART; type <= SH_SCATTER_CHART; type++) {
        ShChart c;
        memset(&c, 0, sizeof c);
        c.type = type;
        c.stacked = type == SH_BARS_CHART ? SH_STACKED : type == SH_AREA_CHART ? SH_PERCENT : 0;
        c.row = 10 + type * 16;
        c.col = 1;
        c.dx = 5;
        c.dy = 3;
        c.width = 300;
        c.height = 200;
        c.legend = type != SH_PIE_CHART;
        snprintf(c.title, sizeof c.title, "Chart <%d>", type);
        if (type != SH_PIE_CHART) {
            strcpy(c.xtitle, "Who");
            strcpy(c.ytitle, "How many");
        }
        c.n = type == SH_PIE_CHART || type == SH_SCATTER_CHART ? 1 : 2;
        for (int j = 0; j < c.n; j++) {
            strcpy(c.series[j].name, j ? "$C$1" : "$B$1");
            strcpy(c.series[j].values, j ? "$C$2:$C$5" : "$B$2:$B$5");
            strcpy(c.series[j].labels, type == SH_SCATTER_CHART ? "$C$2:$C$5" : "$A$2:$A$5");
            c.series[j].color = type == SH_PIE_CHART ? -1 : j ? 0xAA5500 : 0x3366CC;
        }
        if (sh_set_chart(t, type, &c) != 0)
            puts("sheettest: a chart was refused");
    }
    sh_set_hidden(sh_sheet_add(k, -1, "Hidden"), 1);
    return k;
}

static void files(void)
{
    static const char *const names[] = { "/tmp/sheettest.xlsx", "/tmp/sheettest.ods" };
    char why[200];
    ShBook *k = everything();
    ShSheet *t = sh_sheet(k, 0);
    char *was = dumped(k);

    /* Charts and paper follow the cells, and undo. */
    ShChart c;
    sh_insert_rows(t, 0, 2);
    int ok = sh_chart(t, 0, &c) == 0 && !strcmp(c.series[0].values, "$B$4:$B$7");
    sh_sheet_rename(sh_sheet(k, 1), "Other");
    sh_undo(k);
    sh_undo(k);
    char *now = dumped(k);
    check(equal(was, now, "undone") && ok, "charts follow their cells, also back");
    free(now);

    for (int i = 0; i < 2; i++) {
        *why = 0;
        ok = sh_save(k, names[i], why, sizeof why) == 0;
        ShBook *q = ok ? sh_open(names[i], "en", why, sizeof why) : NULL;
        if (!q)
            printf("sheettest: %s: %s\n", names[i], why);
        else if (sh_lost(q))
            printf("sheettest: %s: lost %u\n", names[i], sh_lost(q));
        now = dumped(q);
        ok = q && !sh_lost(q) && !sh_can_undo(q) && equal(was, now, names[i]);
        free(now);
        if (q) {                        /* everything calculated anew is the same */
            sh_recalc(q);
            now = dumped(q);
            ok = equal(was, now, "recalculated") && ok;
            free(now);
            sh_free(q);
        }
        check(ok, i ? "ODS: written and read again, everything is there" : "XLSX: written and read again, everything is there");
    }

    /* Files that are not what they say. */
    FILE *o = fopen(names[0], "r+b");
    if (o) {
        fseek(o, 60, SEEK_SET);
        fputs("this is no longer a zip file's data", o);
        fclose(o);
    }
    ShBook *q = sh_open(names[0], "en", why, sizeof why);
    sh_free(q);
    ok = sh_open("/tmp/there-is-none.ods", "en", why, sizeof why) == NULL && !strcmp(why, "no such file");
    ok = ok && sh_save(k, "/tmp/sheettest.doc", why, sizeof why) == -1 && *why;
    check(ok, "a damaged file, none at all, one of an unknown kind");
    free(was);
    sh_free(k);

    /* A large one. */
    enum { N = 20000 };
    k = sh_new();
    t = sh_sheet(k, 0);
    sh_hold(k, 1);
    for (int y = 0; y < N; y++) {
        char text[40];
        sh_set_number(t, y, 0, y * 1.5);
        snprintf(text, sizeof text, "row %d", y % 100);
        sh_set_text(t, y, 1, text);
        snprintf(text, sizeof text, "=A%d*2+LEN(B%d)", y + 1, y + 1);
        sh_enter(t, y, 2, text);
    }
    sh_hold(k, 0);
    for (int i = 0; i < 2; i++) {
        double from = seconds();
        ok = sh_save(k, names[i], why, sizeof why) == 0;
        double saved = seconds();
        q = ok ? sh_open(names[i], "en", why, sizeof why) : NULL;
        double end = seconds();
        ok = q && sh_value(sh_sheet(q, 0), N - 1, 2).number == sh_value(t, N - 1, 2).number && sh_value(t, N - 1, 2).number == (N - 1) * 3.0 + 6;
        printf("sheettest: %s: 60000 cells written in %.2f s, read in %.2f s\n", names[i], saved - from, end - saved);
        check(ok, "a large file");
        sh_free(q);
        remove(names[i]);
    }
    sh_free(k);
}

/* What the review of December 2026 found: each was wrong once. */
static void once_wrong(void)
{
    char why[200] = "";
    ShBook *k = sh_new();
    ShSheet *q = sh_sheet(k, 0);
    enter(q, "A1", "=IPMT(10%,2,3,1000,0,1)");
    check(!strncmp(shown(q, "A1"), "-63.44", 6), "IPMT, paid at the beginning");
    enter(q, "B2", "1");
    enter(q, "B3", "2");
    enter(q, "B4", "=SUBTOTAL(9,B2:B3)");
    enter(q, "B5", "=SUBTOTAL(9,B2:B4)");
    check(is(shown(q, "B5"), "3"), "SUBTOTAL passes over other SUBTOTALs");
    enter(q, "C1", "=SUBTOTAL(109,B2:B3)");
    sh_set_row_height(q, 2, 2, -1);
    sh_recalc(k);
    check(is(shown(q, "C1"), "1"), "SUBTOTAL(109) passes over hidden rows");

    enter(q, "E1", "1");
    enter(q, "E2", "2");
    enter(q, "E3", "3");
    sh_name_set(k, 0, "dyn", "OFFSET(Sheet1!$E$1,0,0,3,1)");
    enter(q, "F1", "=SUM(dyn)");
    enter(q, "F2", "=SUM(Sheet1!E1:Sheet1!E3)");
    enter(q, "D1", "x");
    enter(q, "D2", "x");
    enter(q, "F3", "=SUMIF(D1:D3,\"x\",E1)");
    enter(q, "E2", "20");
    check(is(shown(q, "F1"), "24") && is(shown(q, "F2"), "24") && is(shown(q, "F3"), "21"),
          "names, ranges by two ends and SUMIF follow a change");
    sh_free(k);

    k = sh_new();
    sh_set_locale(k, "hu");
    q = sh_sheet(k, 0);
    enter(q, "A1", "1,5");
    enter(q, "B1", "2,5");
    check(sh_write_csv(q, "/tmp/sheettest-hu.csv", 0) == 0, "a CSV in Hungarian");
    ShBook *r = sh_open("/tmp/sheettest-hu.csv", "hu", why, sizeof why);
    check(r && is(shown(sh_sheet(r, 0), "A1"), "1,5") && is(shown(sh_sheet(r, 0), "B1"), "2,5"),
          "... read back: the decimal comma does not part cells");
    sh_free(r);
    remove("/tmp/sheettest-hu.csv");
    sh_free(k);

    k = sh_new();
    q = sh_sheet(k, 0);
    enter(q, "A2", "h");
    enter(q, "A3", "1");
    ShRange f = { 1, 0, 2, 0 };
    ShPage pg;
    sh_set_filter(q, &f);
    sh_page(q, &pg);
    pg.title0 = pg.title1 = 1;
    sh_set_page(q, &pg);
    sh_insert_rows(q, 0, 1);
    sh_filter(q, &f);
    sh_page(q, &pg);
    check(f.r0 == 2 && pg.title0 == 2, "the filter and the title rows move with an inserted row");
    sh_free(k);

    k = sh_new();
    q = sh_sheet(k, 0);
    enter(q, "A1", "1");
    sh_restyle(q, (ShRange){ 0, 0, SH_ROWS - 1, SH_COLS - 1 }, bold, NULL);
    check(sh_insert_cols(q, 0, 1) == 0 && is(shown(q, "B1"), "1"),
          "a column inserted after the whole sheet was made bold");
    sh_free(k);

    /* Saving over a file keeps who may read it. */
    k = sh_new();
    enter(sh_sheet(k, 0), "A1", "=_xlfn.UNIQUE(B1:B9)");
    struct stat st;
    int ok = sh_save(k, "/tmp/sheettest-keep.xlsx", why, sizeof why) == 0 &&
             chmod("/tmp/sheettest-keep.xlsx", 0600) == 0 &&
             sh_save(k, "/tmp/sheettest-keep.xlsx", why, sizeof why) == 0 &&
             stat("/tmp/sheettest-keep.xlsx", &st) == 0;
    check(ok && (st.st_mode & 0777) == 0600, "saving over a private file keeps it private");
    r = sh_open("/tmp/sheettest-keep.xlsx", "en", why, sizeof why);
    check(r && strstr(input(sh_sheet(r, 0), "A1"), "UNIQUE(B1:B9)") != NULL,
          "a function not known here comes back as written");
    sh_free(r);
    remove("/tmp/sheettest-keep.xlsx");
    sh_free(k);
}

/* sheettest --dump FILE, sheettest --convert FROM TO, sheettest --make TO */
static int by_hand(char **argv)
{
    char why[200] = "";
    ShBook *k = !strcmp(argv[1], "--make") ? everything() : sh_open(argv[2], "en", why, sizeof why);
    int bad = 0;
    if (k && !strcmp(argv[1], "--dump"))
        dump(k, stdout);
    else if (k)
        bad = sh_save(k, argv[!strcmp(argv[1], "--make") ? 2 : 3], why, sizeof why);
    if (!k || bad)
        fprintf(stderr, "sheettest: %s\n", why);
    else if (sh_lost(k))
        fprintf(stderr, "sheettest: lost: %u\n", sh_lost(k));
    sh_free(k);
    return !k || bad;
}

int main(int argc, char **argv)
{
    if (argc > 2 && !strncmp(argv[1], "--", 2) && (argc > 3 || strcmp(argv[1], "--convert")))
        return by_hand(argv);
    b = sh_new();
    s = b ? sh_sheet(b, 0) : NULL;
    if (!s)
        return 1;
    if (argc > 1) {
        char f[2000], t[SH_SHOWN], why[200] = "";
        snprintf(f, sizeof f, "=%s", argv[1] + (*argv[1] == '='));
        if (sh_enter_why(s, 0, 0, f, why, sizeof why) != 0) {
            fprintf(stderr, "sheettest: %s\n", why);
            return 1;
        }
        sh_shown(s, 0, 0, t, sizeof t, NULL);
        puts(t);
        sh_free(b);
        return 0;
    }
    cells();
    functions();
    formats();
    editing();
    series_and_sorting();
    csv();
    files();
    once_wrong();
    big();
    sh_free(b);
    if (failed)
        printf("sheettest: %d FAILED\n", failed);
    else
        puts("sheettest: all passed");
    return failed != 0;
}
