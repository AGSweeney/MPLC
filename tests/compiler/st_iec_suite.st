(* IEC 61131-3 ST feature suite: each PassN output goes TRUE when the
   corresponding group of checks succeeds. Exercised by
   tests/runtime/test_st_iec_suite.c *)

TYPE
    Color    : (RED, GREEN := 5, BLUE);
    SmallInt : INT (0..100);
    Point    : STRUCT
        px : DINT;
        py : DINT;
    END_STRUCT;
    Vec5     : ARRAY[0..4] OF DINT;
END_TYPE

VAR_GLOBAL
    Pass1 AT %QX0.0 : BOOL; (* control flow: CASE/FOR/EXIT/CONTINUE/WHILE/REPEAT *)
    Pass2 AT %QX0.1 : BOOL; (* integer widths, unsigned, based/typed literals, bit ops *)
    Pass3 AT %QX0.2 : BOOL; (* REAL/LREAL math, conversions, precedence *)
    Pass4 AT %QX0.3 : BOOL; (* TIME/date arithmetic *)
    Pass5 AT %QX0.4 : BOOL; (* strings *)
    Pass6 AT %QX0.5 : BOOL; (* arrays, structs, enums, subranges, %M *)
    Pass7 AT %QX0.6 : BOOL; (* functions, selection functions *)
    Pass8 AT %QX0.7 : BOOL; (* function blocks (user + nested TON) *)
    DebOut AT %QX1.1 : BOOL; (* timed FB output, checked after time advance *)
END_VAR

VAR_GLOBAL
    GlobalGain : DINT := 3;
    MemWord AT %MW0 : WORD;
    MemBit  AT %MX4.3 : BOOL;
END_VAR

FUNCTION AddTwo : DINT
VAR_INPUT
    a : DINT;
    b : DINT;
END_VAR
    AddTwo := a + b;
END_FUNCTION

FUNCTION Fact : DINT
VAR_INPUT
    n : DINT;
END_VAR
VAR
    acc : DINT;
    i   : DINT;
END_VAR
    acc := 1;
    FOR i := 2 TO n DO
        acc := acc * i;
    END_FOR
    Fact := acc;
END_FUNCTION

FUNCTION Clamp01 : LREAL
VAR_INPUT
    x : LREAL;
END_VAR
    IF x < 0.0 THEN
        Clamp01 := 0.0;
        RETURN;
    END_IF
    Clamp01 := LIMIT(0.0, x, 1.0);
END_FUNCTION

FUNCTION SwapInts : BOOL
VAR_IN_OUT
    a : DINT;
    b : DINT;
END_VAR
VAR
    t : DINT;
END_VAR
    t := a;
    a := b;
    b := t;
    SwapInts := TRUE;
END_FUNCTION

FUNCTION_BLOCK Counter
VAR_INPUT
    inc_now : BOOL;
    step    : DINT := 1;
END_VAR
VAR_OUTPUT
    cnt : DINT;
END_VAR
    IF inc_now THEN
        cnt := cnt + step;
    END_IF
END_FUNCTION_BLOCK

FUNCTION_BLOCK Debounce
VAR_INPUT
    signal_in : BOOL;
END_VAR
VAR
    t1 : TON;
END_VAR
VAR_OUTPUT
    q_out : BOOL;
END_VAR
    t1(IN := signal_in, PT := T#50ms);
    q_out := t1.Q;
END_FUNCTION_BLOCK

FUNCTION_BLOCK Doubler
VAR_INPUT
    x : DINT;
END_VAR
VAR_OUTPUT
    y : DINT;
END_VAR
    y := x * 2;
END_FUNCTION_BLOCK

FUNCTION_BLOCK Wrapper
VAR_INPUT
    v : DINT;
END_VAR
VAR
    inner_fb : Doubler;
END_VAR
VAR_OUTPUT
    w : DINT;
END_VAR
    inner_fb(x := v + 1);
    w := inner_fb.y;
END_FUNCTION_BLOCK

PROGRAM Main
VAR
    i, sum, tmp : DINT;
    li  : LINT;
    ud  : UDINT;
    w   : WORD;
    bmask  : BYTE := 16#F0;
    r   : REAL;
    lr  : LREAL;
    t   : TIME;
    d1  : DATE;
    d2  : DATE;
    s1  : STRING[32] := 'Hello';
    s2  : STRING[32];
    arr : Vec5;
    grid : ARRAY[1..2, 1..3] OF INT;
    p   : Point;
    c   : Color;
    sm  : SmallInt := 42;
    ctr : Counter;
    deb : Debounce;
    wrp : Wrapper;
    enoflag : BOOL;
    ok  : BOOL;
END_VAR

    (* ---- group 1: control flow ---- *)
    ok := TRUE;

    sum := 0;
    FOR i := 1 TO 10 DO
        IF i = 3 THEN
            CONTINUE;
        END_IF
        IF i > 8 THEN
            EXIT;
        END_IF
        sum := sum + i;
    END_FOR
    (* 1+2+4+5+6+7+8 = 33 *)
    ok := ok AND sum = 33;

    sum := 0;
    FOR i := 10 TO 2 BY -2 DO
        sum := sum + i;
    END_FOR
    ok := ok AND sum = 30;

    tmp := 7;
    CASE tmp OF
        1, 2:      sum := 100;
        3..6:      sum := 200;
        7, 9..11:  sum := 300;
    ELSE
        sum := 400;
    END_CASE
    ok := ok AND sum = 300;

    sum := 1;
    WHILE sum < 100 DO
        sum := sum * 2;
    END_WHILE
    ok := ok AND sum = 128;

    sum := 0;
    REPEAT
        sum := sum + 10;
    UNTIL sum >= 25
    END_REPEAT;
    ok := ok AND sum = 30;

    Pass1 := ok;

    (* ---- group 2: integer widths / literals / bit ops ---- *)
    ok := TRUE;
    li := 4_000_000_000;
    li := li * 3;
    ok := ok AND li = 12000000000;
    ok := ok AND LINT_TO_DINT(li MOD 7) = 2;

    ud := 4000000000;
    ok := ok AND ud > 2000000000;      (* unsigned compare *)
    ok := ok AND ud / 2 = 2000000000;

    ok := ok AND 2#1010 = 10;
    ok := ok AND 8#17 = 15;
    ok := ok AND 16#FF = 255;
    ok := ok AND INT#-5 + 10 = 5;

    w := WORD#16#0F0F;
    w := ROL(w, 4);
    ok := ok AND w = WORD#16#F0F0;
    ok := ok AND SHL(BYTE#1, 3) = BYTE#8;
    ok := ok AND SHR(bmask, 4) = BYTE#16#0F;
    ok := ok AND (bmask AND BYTE#16#30) = BYTE#16#30;
    ok := ok AND (BYTE#16#0F OR BYTE#16#F0) = BYTE#16#FF;
    ok := ok AND (NOT BYTE#16#F0) = BYTE#16#0F;
    ok := ok AND (BYTE#16#FF XOR BYTE#16#0F) = BYTE#16#F0;

    Pass2 := ok;

    (* ---- group 3: reals, conversions, precedence ---- *)
    ok := TRUE;
    lr := SQRT(2.0);
    ok := ok AND ABS(lr * lr - 2.0) < 0.000001;
    r := 2.5;
    ok := ok AND REAL_TO_DINT(r) = 2;       (* round half to even *)
    ok := ok AND REAL_TO_DINT(3.5) = 4;
    ok := ok AND TRUNC(3.9) = 3;
    ok := ok AND DINT_TO_LREAL(9) ** 0.5 = 3.0;
    ok := ok AND EXPT(2.0, 10.0) = 1024.0;
    ok := ok AND 2 + 3 * 4 = 14;            (* precedence *)
    ok := ok AND (TRUE AND 1 = 1);          (* compare binds tighter than AND *)
    ok := ok AND ATAN2(0.0, 1.0) = 0.0;

    Pass3 := ok;

    (* ---- group 4: time / date ---- *)
    ok := TRUE;
    t := T#1s + T#500ms;
    ok := ok AND t = T#1500ms;
    t := t * 2;
    ok := ok AND t = T#3s;
    ok := ok AND T#1h30m = T#5400s;
    ok := ok AND TIME#2s - TIME#500ms = T#1.5s;
    d1 := D#2026-07-02;
    d2 := D#2026-07-01;
    ok := ok AND d1 - d2 = T#1d;
    ok := ok AND TOD#12:30:15 - TOD#12:30:00 = T#15s;

    Pass4 := ok;

    (* ---- group 5: strings ---- *)
    ok := TRUE;
    s2 := CONCAT(s1, ', world');
    ok := ok AND LEN(s2) = 12;
    ok := ok AND s2 = 'Hello, world';
    ok := ok AND LEFT(s2, 5) = 'Hello';
    ok := ok AND RIGHT(s2, 5) = 'world';
    ok := ok AND MID(s2, 5, 8) = 'world';
    ok := ok AND FIND(s2, 'world') = 8;
    ok := ok AND INSERT('AC', 'B', 1) = 'ABC';
    ok := ok AND DELETE('ABXC', 1, 3) = 'ABC';
    ok := ok AND REPLACE('AXC', 'B', 1, 2) = 'ABC';
    ok := ok AND 'abc' < 'abd';

    Pass5 := ok;

    (* ---- group 6: arrays, structs, enums, %M ---- *)
    ok := TRUE;
    FOR i := 0 TO 4 DO
        arr[i] := i * i;
    END_FOR
    sum := 0;
    FOR i := 0 TO 4 DO
        sum := sum + arr[i];
    END_FOR
    ok := ok AND sum = 30;

    grid[1, 1] := 10;
    grid[2, 3] := 60;
    ok := ok AND grid[1, 1] + grid[2, 3] = 70;

    p.px := 3;
    p.py := 4;
    ok := ok AND p.px * p.px + p.py * p.py = 25;

    c := BLUE;
    ok := ok AND c = Color#BLUE;
    CASE c OF
        Color#RED:   tmp := 1;
        Color#GREEN: tmp := 2;
        Color#BLUE:  tmp := 3;
    END_CASE
    ok := ok AND tmp = 3;

    ok := ok AND sm = 42;

    MemWord := WORD#16#BEEF;
    MemBit := TRUE;
    ok := ok AND MemWord = WORD#16#BEEF;
    ok := ok AND MemBit;

    Pass6 := ok;

    (* ---- group 7: functions ---- *)
    ok := TRUE;
    ok := ok AND AddTwo(2, 3) = 5;
    ok := ok AND AddTwo(a := 10, b := GlobalGain) = 13;
    ok := ok AND Fact(5) = 120;
    ok := ok AND Fact(AddTwo(2, 3)) = 120;   (* nested call *)
    ok := ok AND Clamp01(2.5) = 1.0;
    ok := ok AND Clamp01(-1.0) = 0.0;
    ok := ok AND MIN(3, 1, 2) = 1;
    ok := ok AND MAX(3, 1, 2) = 3;
    ok := ok AND SEL(TRUE, 10, 20) = 20;
    ok := ok AND MUX(2, 10, 20, 30, 40) = 30;
    ok := ok AND LIMIT(0, 15, 10) = 10;
    ok := ok AND MOVE(41) + 1 = 42;

    (* VAR_IN_OUT copy-in / copy-out *)
    sum := 3;
    tmp := 4;
    SwapInts(a := sum, b := tmp);
    ok := ok AND sum = 4 AND tmp = 3;

    (* dynamic FOR direction (BY is a variable) *)
    tmp := -1;
    sum := 0;
    FOR i := 5 TO 1 BY tmp DO
        sum := sum + i;
    END_FOR
    ok := ok AND sum = 15;

    Pass7 := ok;

    (* ---- group 8: function blocks ---- *)
    ok := TRUE;
    ctr(inc_now := TRUE, step := 2);
    ctr(inc_now := TRUE);                    (* step keeps last value (2) *)
    ctr(inc_now := FALSE);
    ok := ok AND ctr.cnt = 4;
    ctr(inc_now := TRUE, step := 1, cnt => tmp);
    ok := ok AND tmp = 5;

    (* nested user FB inside user FB, incl. member path reads *)
    wrp(v := 10);
    ok := ok AND wrp.w = 22;
    ok := ok AND wrp.inner_fb.y = 22;

    (* EN/ENO on an FB invocation statement *)
    wrp(EN := FALSE, ENO => enoflag, v := 100);
    ok := ok AND wrp.w = 22 AND NOT enoflag;  (* skipped: w unchanged *)
    wrp(EN := TRUE, ENO => enoflag, v := 20);
    ok := ok AND wrp.w = 42 AND enoflag;

    deb(signal_in := TRUE);
    DebOut := deb.q_out;

    Pass8 := ok;
END_PROGRAM
