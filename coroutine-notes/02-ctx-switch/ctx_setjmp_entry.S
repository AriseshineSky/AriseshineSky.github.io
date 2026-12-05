    .text
    .globl co_body
    .type co_body,@function
co_body:
    call co_main
    ud2
    .size co_body, .-co_body
