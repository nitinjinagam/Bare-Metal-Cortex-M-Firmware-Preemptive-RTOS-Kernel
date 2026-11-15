target remote localhost:1234
set pagination off
set confirm off
break Reset_Handler
break main
break milestone0_checkpoint
continue
# Hit Reset_Handler
info registers sp pc
continue
# Hit main: check initial values
print/x g_test_data
print/x g_test_bss
continue
# Hit milestone0_checkpoint: check modified values
print/x g_test_data
print/x g_test_bss
print/x g_mpu_type
quit
