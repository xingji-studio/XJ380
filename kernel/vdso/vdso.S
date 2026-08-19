.section .text

.globl __vdso_getcpu
.type __vdso_getcpu, @function
__vdso_getcpu:
    mov $309, %eax
    syscall
    ret
.size __vdso_getcpu, . - __vdso_getcpu

.globl __vdso_clock_gettime
.type __vdso_clock_gettime, @function
__vdso_clock_gettime:
    mov $228, %eax
    syscall
    ret
.size __vdso_clock_gettime, . - __vdso_clock_gettime

.globl __vdso_gettimeofday
.type __vdso_gettimeofday, @function
__vdso_gettimeofday:
    mov $96, %eax
    syscall
    ret
.size __vdso_gettimeofday, . - __vdso_gettimeofday

.globl __vdso_time
.type __vdso_time, @function
__vdso_time:
    mov $201, %eax
    syscall
    ret
.size __vdso_time, . - __vdso_time

.section .note.GNU-stack,"",@progbits
