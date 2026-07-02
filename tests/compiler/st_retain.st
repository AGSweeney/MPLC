(* RETAIN persistence check: BootCount survives a warm restart.
   Exercised by tests/runtime/test_st_retain.c *)

VAR_GLOBAL RETAIN
    BootCount : DINT;
END_VAR

VAR_GLOBAL
    RetainedOk AT %QX0.0 : BOOL;
END_VAR

PROGRAM Main
    BootCount := BootCount + 1;
    (* First run executes exactly 3 cycles (BootCount 1..3). After the
       warm restart the first cycle must see the retained value. *)
    RetainedOk := BootCount = 4;
END_PROGRAM
