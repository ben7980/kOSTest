set pagination off
set confirm off
set architecture aarch64
target remote :1234
break kmain
continue
