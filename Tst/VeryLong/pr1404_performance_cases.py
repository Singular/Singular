#!/usr/bin/env python3
"""Write the labeled Singular inputs used for the PR #1404 timing table.

Each generated file is timed in a fresh Singular process.  Keeping the cases
separate avoids parser state from an earlier case affecting a later result.
"""

from argparse import ArgumentParser
from pathlib import Path


LONG_LIST = ",".join(["a"] * 64)
BLOCK_COMMENT = "a" * 240
LONG_BODY_COMMENT = "a" * 8192

MULTILINE_ASSIGNMENTS = "int a=1;int b=2;list l;\n" + "l=(\na,\nb\n);\n" * 100000
MULTILINE_LISTS = MULTILINE_ASSIGNMENTS + "print(l[2]);quit;\n"
ARROW_FREE_LISTS = "// key => value\n" + MULTILINE_LISTS

CASES = {
    # Existing spielwiese syntax.  These are the primary non-regression cases.
    "multiline_no_arrow": ("ordinary multiline lists", ARROW_FREE_LISTS),
    "multiline_arrow_comment": ("ordinary lists after an arrow in a comment",
                                "// key -> value\n" + MULTILINE_LISTS),
    "multiline_lambda_example_comment": ("ordinary lists after a commented lambda example",
                                         "// example (x) -> { return(x); }\n" + MULTILINE_LISTS),
    "multiline_htable": ("ordinary lists after a hash-table entry",
                         'htable h=htable("key"->1);\n' + MULTILINE_LISTS),
    "multiline_limit_no_arrow": ("ordinary lists in an 8 MiB file",
                                 ARROW_FREE_LISTS.ljust(8 * 1024 * 1024)),
    "multiline_large_no_arrow": ("same program in an 8 MiB + 1 byte file",
                                 ARROW_FREE_LISTS.ljust(8 * 1024 * 1024 + 1)),
    "group_comment_arrow": ("grouped addition with an arrow inside a block comment",
                            "int s;for(int i=0;i<180000;i++){s=(i/*" + "a" * 118 + "->"
                            + "b" * 120 + "*/+1);}print(s);quit;\n"),
    "group_comment_lambda_example": (
        "grouped addition with a complete lambda example inside a block comment",
        "int s;for(int i=0;i<180000;i++){s=(i/*" + "a" * 110
        + " (x) -> {return(x);} " + "b" * 110 + "*/+1);}print(s);quit;\n",
    ),
    "proc0_600k": (
        "600,000 empty calls to the named procedure id",
        "proc id(){return(1);};int s;for(int i=0;i<600000;i++){s=id();}s;quit;\n",
    ),
    "proc_def_used_150k": (
        "150,000 calls to id returning its def argument",
        "proc id(def x){return(x);};int s;for(int i=0;i<150000;i++){s=id(i);}s;quit;\n",
    ),
    "proc2_int_used_600k": (
        "600,000 calls to id adding two int arguments",
        "proc id(int x,int y){return(x+y);};int s;for(int i=0;i<600000;i++){s=id(i,i);}s;quit;\n",
    ),
    "plain_loop": (
        "existing syntax: assignment in a tight loop",
        "int s;for(int i=0;i<1500000;i++){s=i;}s;quit;\n",
    ),
    "group_loop": (
        "existing syntax: parenthesized identifier in a tight loop",
        "int s;for(int i=0;i<1500000;i++){s=(i);}s;quit;\n",
    ),
    "group_ws_var_loop": (
        "existing syntax: parenthesized identifier with leading whitespace",
        "int s;for(int i=0;i<1500000;i++){s=( i);}s;quit;\n",
    ),
    "group_identifier_block_comment_100k": (
        "existing syntax: block comment after a grouped identifier",
        "int s;for(int i=0;i<600000;i++){s=(i/*"
        + BLOCK_COMMENT
        + "*/+1);}s;quit;\n",
    ),
    "nested8_loop": (
        "existing syntax: eight nested parentheses",
        "int s;for(int i=0;i<1200000;i++){s=((((((((i))))))));}s;quit;\n",
    ),
    "ambiguous_long_list_loop": (
        "existing syntax: 64-item parenthesized expression list",
        f"int a=1;list l;for(int i=0;i<150000;i++){{l=({LONG_LIST});}}"
        "size(l);quit;\n",
    ),
    "multiline_exprlist_flat": (
        "existing syntax: 200,000 multiline expression lists",
        "int a=1;int b=2;list l;\n"
        + ("l=(\na,\nb\n);\n" * 200000)
        + "size(l);quit;\n",
    ),
    "line_comments_flat": (
        "existing syntax: 300,000 lambda-looking line comments",
        "int s=7;\n"
        + ("// ignored ) -> { ordinary comment\n" * 300000)
        + "s;quit;\n",
    ),
    "ordinary_whitespace_flat": (
        "existing syntax: 600,000 whitespace-only line pairs",
        "int s=7;\n" + ("        \n\t \r\n" * 600000) + "s;quit;\n",
    ),
    "multiline_long_parens": (
        "existing syntax: 60 parenthesized sums spanning 5,000 lines",
        "int s;\n"
        + (("s=(\n" + "+\n".join(["1"] * 5000) + "\n);\n") * 60)
        + "s;quit;\n",
    ),
    "proc_calls": (
        "existing syntax: typed procedure call",
        "proc id(int x){return(x);};int s;for(int i=0;i<600000;i++){s=id(i);}"
        "s;quit;\n",
    ),
    "proc_def_unused": (
        "existing syntax: def procedure argument",
        "proc id(def x){return(1);};int s;for(int i=0;i<600000;i++){s=id(i);}"
        "s;quit;\n",
    ),
    "ordinary_empty_calls": (
        "existing syntax: zero-argument procedure call",
        "proc f(){return(1);};int s;for(int i=0;i<750000;i++){s=f();}s;quit;\n",
    ),
    "ordinary_empty_ws_calls": (
        "existing syntax: zero-argument call containing whitespace",
        "proc f(){return(1);};int s;for(int i=0;i<750000;i++){s=f( );}s;quit;\n",
    ),
    "ordinary_two_identifier_arg_calls": (
        "existing syntax: two identifier arguments",
        "proc f(int x,int y){return(x+y);};int one=1;int s;"
        "for(int i=0;i<500000;i++){s=f(i,one);}s;quit;\n",
    ),
    "legacy_lambda": (
        "existing syntax: legacy lambda calls",
        "proc f=x->{x+1};int s;for(int i=0;i<500000;i++){s=f(i);}s;quit;\n",
    ),
    "ordinary_proc_create_kill": (
        "existing syntax: procedure construction and destruction",
        "for(int i=0;i<750000;i++){proc f(){return(1);};kill f;}quit;\n",
    ),
    "ordinary_int_create_kill": (
        "existing syntax: integer construction and destruction",
        "for(int i=0;i<1000000;i++){int f=1;kill f;}quit;\n",
    ),
    "ordinary_map_create_kill": (
        "existing syntax: map construction and destruction",
        "ring r=0,x,dp;for(int i=0;i<800000;i++){map f;kill f;}quit;\n",
    ),
    "ordinary_map_reassign": (
        "existing syntax: map assignment",
        "ring r=0,x,dp;map f,g;for(int i=0;i<800000;i++){f=g;}"
        "kill f,g;quit;\n",
    ),
    "legacy_lambda_create_kill": (
        "existing syntax: legacy lambda construction and destruction",
        "for(int i=0;i<700000;i++){proc f=x->{x+1};kill f;}quit;\n",
    ),
    "legacy_lambda_longbody_create_kill": (
        "legacy lambda construction with an 8 KiB comment, for PR builds",
        "for(int i=0;i<10000;i++){proc f=x->{/*" + LONG_BODY_COMMENT
        + "*/x+1};kill f;}quit;\n",
    ),
    "cyclic6_x20": (
        "existing syntax: repeated cyclic(6) Groebner basis computation",
        "LIB \"polylib.lib\";\nring r=0,(x1,x2,x3,x4,x5,x6),dp;\n"
        "ideal I=cyclic(6);\noption(redSB);\nideal G;\n"
        "for(int j=0;j<20;j++){G=std(I);}\nsize(G);\nquit;\n",
    ),
    # New parameter-list lambda syntax.  spielwiese has no reference value.
    "new_lambda_after_lists": (
        "100,000 ordinary multiline lists followed by a typed lambda",
        MULTILINE_ASSIGNMENTS + "proc f=(int x)->{return(x+1);};print(f(l[2]));quit;\n",
    ),
    "new_lambda_empty_calls": (
        "new syntax: zero-argument lambda calls",
        "proc f=()->{return(1);};int s;for(int i=0;i<250000;i++){s=f();}"
        "s;quit;\n",
    ),
    "new_lambda": (
        "new syntax: typed lambda calls",
        "proc f=(int x)->{return(x+1);};int s;for(int i=0;i<100000;i++){s=f(i);}"
        "s;quit;\n",
    ),
    "new_lambda_create_kill": (
        "new syntax: typed lambda construction and destruction",
        "for(int i=0;i<600000;i++){proc f=(int x)->{return(x+1);};kill f;}quit;\n",
    ),
    "new_lambda_reassign": (
        "new syntax: typed lambda reassignment",
        "proc f=(int x)->{return(x);};for(int i=0;i<250000;i++){"
        "f=(int x)->{return(x+1);};}kill f;quit;\n",
    ),
    "new_lambda_longbody_create_kill": (
        "new syntax: lambda construction with an 8 KiB body comment",
        "for(int i=0;i<10000;i++){proc f=(int x)->{/*"
        + LONG_BODY_COMMENT
        + "*/return(x+1);};kill f;}quit;\n",
    ),
}


# Keep the common one- and two-argument calls comparable: identical iteration
# counts, int versus def parameters, and used versus unused argument values.
for arity in (1, 2):
    for parameter_type in ("int", "def"):
        for used in (False, True):
            label = f"proc{arity}_{parameter_type}_{'used' if used else 'unused'}"
            parameters = ",".join(f"{parameter_type} {name}" for name in ("x", "y")[:arity])
            expression = ("x" if arity == 1 else "x+y") if used else "1"
            arguments = "i" if arity == 1 else "i,one"
            CASES[label] = (
                f"existing syntax: {arity} {parameter_type} argument(s), "
                + ("used" if used else "unused"),
                f"proc f({parameters}){{return({expression});}};int one=1;int s;"
                f"for(int i=0;i<600000;i++){{s=f({arguments});}}s;quit;\n",
            )


def main() -> None:
    parser = ArgumentParser()
    parser.add_argument(
        "output_dir",
        nargs="?",
        type=Path,
        default=Path("pr1404-performance-inputs"),
    )
    parser.add_argument("--list", action="store_true", dest="list_cases")
    args = parser.parse_args()

    if args.list_cases:
        for label, (description, _) in CASES.items():
            print(f"{label}: {description}")
        return

    args.output_dir.mkdir(parents=True, exist_ok=True)
    for label, (description, source) in CASES.items():
        path = args.output_dir / f"{label}.sing"
        path.write_text(source, encoding="utf-8")
        print(f"{label}: {description} -> {path}")


if __name__ == "__main__":
    main()
