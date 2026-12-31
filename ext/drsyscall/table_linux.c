/* **********************************************************
 * Copyright (c) 2010-2025 Google, Inc.  All rights reserved.
 * Copyright (c) 2009-2010 VMware, Inc.  All rights reserved.
 * **********************************************************/

/* Dr. Memory: the memory debugger
 *
 * This library is free software; you can redistribute it and/or
 * modify it under the terms of the GNU Lesser General Public
 * License as published by the Free Software Foundation;
 * version 2.1 of the License, and no later version.

 * This library is distributed in the hope that it will be useful,
 * but WITHOUT ANY WARRANTY; without even the implied warranty of
 * MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE. See the GNU
 * Library General Public License for more details.

 * You should have received a copy of the GNU Lesser General Public
 * License along with this library; if not, write to the Free Software
 * Foundation, Inc., 51 Franklin Street, Fifth Floor, Boston, MA 02110-1301 USA.
 */

#include "dr_api.h"
#include "drsyscall.h"
#include "drsyscall_os.h"
#include "linux_defines.h"
#include "table_defines.h"
#include "syscall.h"

extern syscall_info_t syscall_ioctl_info[];

/* Created from ./mksystable_linux.pl
 * And then manually:
 * - filling in params for those marked "Missing prototype"
 * - filling in params for those marked "special-case"
 * - replacing U with W or R
 * - updating sizeof(char) and sizeof(void)
 *
 * XXX i#92: still a lot of missing details below!
 */

/* clang-format off */
syscall_info_t syscall_info[] = {
    {{PACKNUM(219,0,0,SYS_restart_syscall),0},"restart_syscall", OK, RLONG, 0,},
    {{PACKNUM(60,1,1,SYS_exit),0},"exit", OK, RLONG, 1,
     {
         {0, sizeof(int), SYSARG_INLINED, DRSYS_TYPE_SIGNED_INT, .arg_name = "error_code"},
     }
    },
    {{PACKNUM(57,2,2,-1),0},"fork", OK, RLONG, 0,},
    {{PACKNUM(0,3,3,SYS_read),0},"read", OK, RLONG, 3,
     {
         {0, sizeof(unsigned int), SYSARG_INLINED, DRSYS_TYPE_UNSIGNED_INT, .arg_name = "fd"},
         {1, -2, W, .arg_name = "buf"},
         {1, RET, W},
         {2, sizeof(size_t), SYSARG_INLINED, DRSYS_TYPE_UNSIGNED_INT, .arg_name = "count"},
     }
    },
    {{PACKNUM(1,4,4,SYS_write),0},"write", OK, RLONG, 3,
     {
         {0, sizeof(unsigned int), SYSARG_INLINED, DRSYS_TYPE_UNSIGNED_INT, .arg_name = "fd"},
         {1, -2, R, .arg_name = "buf"},
         {2, sizeof(size_t), SYSARG_INLINED, DRSYS_TYPE_UNSIGNED_INT, .arg_name = "count"},
     }
    },
    {{PACKNUM(2,5,5,-1),0},"open", OK, RLONG, 2,
     {
         {0,0, R|CT, CSTRING, .arg_name = "filename"},
         {1, sizeof(int), SYSARG_INLINED, DRSYS_TYPE_SIGNED_INT, .arg_name = "flags"},
     }
    }, /*special-cased: 3rd arg not always required*/
    {{PACKNUM(3,6,6,SYS_close),0},"close", OK, RLONG, 1,
     {
         {0, sizeof(unsigned int), SYSARG_INLINED, DRSYS_TYPE_UNSIGNED_INT, .arg_name = "fd"},
     }
    },
    {{PACKNUM(-1,7,7,-1),0},"waitpid", OK, RLONG, 3,
     {
         {0, sizeof(pid_t), SYSARG_INLINED, DRSYS_TYPE_SIGNED_INT, .arg_name = "pid"},
         {1, sizeof(int), W, .arg_name = "stat_addr"},
         {2, sizeof(int), SYSARG_INLINED, DRSYS_TYPE_SIGNED_INT, .arg_name = "options"},
     }
    },
    {{PACKNUM(85,8,8,-1),0},"creat", OK, RLONG, 2,
     {
         {0,0, R|CT, CSTRING, .arg_name = "pathname"},
         {1, sizeof(mode_t), SYSARG_INLINED, DRSYS_TYPE_UNSIGNED_INT, .arg_name = "mode"},
     }
    },
    {{PACKNUM(86,9,9,-1),0},"link", OK, RLONG, 2,
     {
         {0,0, R|CT, CSTRING, .arg_name = "oldname"},
         {1,0, R|CT, CSTRING, .arg_name = "newname"},
     }
    },
    {{PACKNUM(87,10,10,-1),0},"unlink", OK, RLONG, 1,
     {
         {0,0, R|CT, CSTRING, .arg_name = "pathname"},
     }
    },
    {{PACKNUM(59,11,11,SYS_execve),0},"execve", OK, RLONG, 3,
     {
         {0, 0, R|CT, CSTRING, .arg_name = "filename"},
         {1, sizeof(char **), R|CT, DRSYS_TYPE_CSTRARRAY, .arg_name = "argv"},
         {2, sizeof(char **), R|CT, DRSYS_TYPE_CSTRARRAY, .arg_name = "envp"},
     }
    },
    {{PACKNUM(80,12,12,SYS_chdir),0},"chdir", OK, RLONG, 1,
     {
         {0,0, R|CT, CSTRING, .arg_name = "filename"},
     }
    },
    {{PACKNUM(201,13,13,-1),0},"time", OK, RLONG, 1,
     {
         {0, sizeof(time_t), W, .arg_name = "tloc"},
     }
    },
    {{PACKNUM(133,14,14,-1),0},"mknod", OK, RLONG, 3,
     {
         {0,0, R|CT, CSTRING, .arg_name = "filename"},
         {1, sizeof(mode_t), SYSARG_INLINED, DRSYS_TYPE_UNSIGNED_INT, .arg_name = "mode"},
         {2, sizeof(unsigned int), SYSARG_INLINED, DRSYS_TYPE_UNSIGNED_INT, .arg_name = "dev"},
     }
    },
    {{PACKNUM(90,15,15,-1),0},"chmod", OK, RLONG, 2,
     {
         {0,0, R|CT, CSTRING, .arg_name = "filename"},
         {1, sizeof(mode_t), SYSARG_INLINED, DRSYS_TYPE_UNSIGNED_INT, .arg_name = "mode"},
     }
    },
    {{PACKNUM(-1,16,16,-1),0},"lchown16", OK, RLONG, 3,
     {
         {0,0, R|CT, CSTRING, .arg_name = "filename"},
         {1, sizeof(__kernel_old_uid_t), SYSARG_INLINED, DRSYS_TYPE_UNSIGNED_INT, .arg_name = "user"},
         {2, sizeof(__kernel_old_gid_t), SYSARG_INLINED, DRSYS_TYPE_UNSIGNED_INT, .arg_name = "group"},
     }
    },
    {{PACKNUM(-1,17,17,-1),0},"ni_syscall", OK, RLONG, 0,},
#if !defined(SYS) && !defined(AARCH64)
    {{PACKNUM(-1,18,18,-1),0},"stat", OK, RLONG, 2,
     {
         {0,0, R|CT, CSTRING, .arg_name = "filename"},
         {1, sizeof(struct __old_kernel_stat), W, .arg_name = "statbuf"},
     }
    },
#endif
    {{PACKNUM(4,-1,-1,-1),0},"stat", OK, RLONG, 2,
     {
         {0,0, R|CT, CSTRING, .arg_name = "filename"},
         {1, sizeof(struct stat), W, .arg_name = "statbuf"},
     }
    },
    {{PACKNUM(8,19,19,SYS_lseek),0},"lseek", OK, RLONG, 3,
     {
         {0, sizeof(unsigned int), SYSARG_INLINED, DRSYS_TYPE_UNSIGNED_INT, .arg_name = "fd"},
         {1, sizeof(off_t), SYSARG_INLINED, DRSYS_TYPE_SIGNED_INT, .arg_name = "offset"},
         {2, sizeof(unsigned int), SYSARG_INLINED, DRSYS_TYPE_UNSIGNED_INT, .arg_name = "whence"},
     }
    },
    {{PACKNUM(39,20,20,SYS_getpid),0},"getpid", OK, RLONG, 0,},
    {{PACKNUM(165,21,21,SYS_mount),0},"mount", OK, RLONG, 5,
     {
         /*XXX: 4 varies: ignore for now*/
         {0,0, R|CT, CSTRING, .arg_name = "dev_name"},
         {1,0, R|CT, CSTRING, .arg_name = "dir_name"},
         {2,0, R|CT, CSTRING, .arg_name = "type"},
         {3, sizeof(unsigned long), SYSARG_INLINED, DRSYS_TYPE_UNSIGNED_INT, .arg_name = "flags"},
         {4, sizeof(void *), SYSARG_INLINED, DRSYS_TYPE_POINTER, .arg_name = "data"},
     }
    },
    {{PACKNUM(-1,22,22,-1),0},"umount", OK, RLONG, 1,
     {
         {0,0, R|CT, CSTRING, .arg_name = "name"},
     }
    },
    {{PACKNUM(-1,23,23,-1),0},"setuid16", OK, RLONG, 1,
     {
         {0, sizeof(__kernel_old_uid_t), SYSARG_INLINED, DRSYS_TYPE_UNSIGNED_INT, .arg_name = "uid"},
     }
    },
    {{PACKNUM(-1,24,24,-1),0},"getuid16", OK, RLONG, 0,},
    {{PACKNUM(-1,25,25,-1),0},"stime", OK, RLONG, 1,
     {
         {0, sizeof(time_t), R, .arg_name = "tptr"},
     }
    },
    {{PACKNUM(101,26,26,SYS_ptrace),0},"ptrace", OK, RLONG, 4,
     {
         {0, sizeof(long), SYSARG_INLINED, DRSYS_TYPE_SIGNED_INT, .arg_name = "request"},
         {1, sizeof(long), SYSARG_INLINED, DRSYS_TYPE_SIGNED_INT, .arg_name = "pid"},
         {2, sizeof(unsigned long), SYSARG_INLINED, DRSYS_TYPE_UNSIGNED_INT, .arg_name = "addr"},
         {3, sizeof(unsigned long), SYSARG_INLINED, DRSYS_TYPE_UNSIGNED_INT, .arg_name = "data"},
     }
    },
    {{PACKNUM(37,27,27,-1),0},"alarm", OK, RLONG, 1,
     {
         {0, sizeof(unsigned int), SYSARG_INLINED, DRSYS_TYPE_UNSIGNED_INT, .arg_name = "seconds"},
     }
    },
#if !defined(SYS) && !defined(AARCH64)
    {{PACKNUM(-1,28,28,SYS_fstat),0},"fstat", OK, RLONG, 2,
     {
         {0, sizeof(unsigned int), SYSARG_INLINED, DRSYS_TYPE_UNSIGNED_INT, .arg_name = "fd"},
         {1, sizeof(struct __old_kernel_stat), W, .arg_name = "statbuf"},
     }
    },
#endif
    {{PACKNUM(5,-1,-1,SYS_fstat),0},"fstat", OK, RLONG, 2,
     {
         {0, sizeof(unsigned int), SYSARG_INLINED, DRSYS_TYPE_UNSIGNED_INT, .arg_name = "fd"},
         {1, sizeof(struct stat), W, .arg_name = "statbuf"},
     }
    },
    {{PACKNUM(34,29,29,-1),0},"pause", OK, RLONG, 0,},
    {{PACKNUM(132,30,30,-1),0},"utime", OK, RLONG, 2,
     {
         {0,0, R|CT, CSTRING, .arg_name = "filename"},
         {1, sizeof(struct utimbuf), R, .arg_name = "times"},
     }
    },
    {{PACKNUM(-1,31,31,-1),0},"ni_syscall", OK, RLONG, 0,},
    {{PACKNUM(-1,32,32,-1),0},"ni_syscall", OK, RLONG, 0,},
    {{PACKNUM(21,33,33,-1),0},"access", OK, RLONG, 2,
     {
         {0,0, R|CT, CSTRING, .arg_name = "filename"},
         {1, sizeof(int), SYSARG_INLINED, DRSYS_TYPE_SIGNED_INT, .arg_name = "mode"},
     }
    },
    {{PACKNUM(-1,34,34,-1),0},"nice", OK, RLONG, 1,
     {
         {0, sizeof(int), SYSARG_INLINED, DRSYS_TYPE_SIGNED_INT, .arg_name = "increment"},
     }
    },
    {{PACKNUM(-1,35,35,-1),0},"ni_syscall", OK, RLONG, 0,},
    {{PACKNUM(162,36,36,SYS_sync),0},"sync", OK, RLONG, 0,},
    {{PACKNUM(62,37,37,SYS_kill),0},"kill", OK, RLONG, 2,
     {
         {0, sizeof(pid_t), SYSARG_INLINED, DRSYS_TYPE_SIGNED_INT, .arg_name = "pid"},
         {1, sizeof(int), SYSARG_INLINED, DRSYS_TYPE_SIGNED_INT, .arg_name = "sig"},
     }
    },
    {{PACKNUM(82,38,38,-1),0},"rename", OK, RLONG, 2,
     {
         {0,0, R|CT, CSTRING, .arg_name = "oldname"},
         {1,0, R|CT, CSTRING, .arg_name = "newname"},
     }
    },
    {{PACKNUM(83,39,39,-1),0},"mkdir", OK, RLONG, 2,
     {
         {0,0, R|CT, CSTRING, .arg_name = "pathname"},
         {1, sizeof(mode_t), SYSARG_INLINED, DRSYS_TYPE_UNSIGNED_INT, .arg_name = "mode"},
     }
    },
    {{PACKNUM(84,40,40,-1),0},"rmdir", OK, RLONG, 1,
     {
         {0,0, R|CT, CSTRING, .arg_name = "pathname"},
     }
    },
    {{PACKNUM(32,41,41,SYS_dup),0},"dup", OK, RLONG, 1,
     {
         {0, sizeof(unsigned int), SYSARG_INLINED, DRSYS_TYPE_UNSIGNED_INT, .arg_name = "fildes"},
     }
    },
    {{PACKNUM(22,42,42,-1),0},"pipe", OK, RLONG, 1,
     {
         {0,2*sizeof(int), W, .arg_name = "fildes"},
     }
    },
    {{PACKNUM(100,43,43,SYS_times),0},"times", OK, RLONG, 1,
     {
         {0, sizeof(struct tms), W, .arg_name = "tbuf"},
     }
    },
    {{PACKNUM(-1,44,44,-1),0},"ni_syscall", OK, RLONG, 0,},
    {{PACKNUM(12,45,45,SYS_brk),0},"brk", OK, RLONG, 1,
     {
         {0, sizeof(unsigned long), SYSARG_INLINED, DRSYS_TYPE_UNSIGNED_INT, .arg_name = "brk"},
     }
    },
    {{PACKNUM(-1,46,46,-1),0},"setgid16", OK, RLONG, 1,
     {
         {0, sizeof(__kernel_old_gid_t), SYSARG_INLINED, DRSYS_TYPE_UNSIGNED_INT, .arg_name = "gid"},
     }
    },
    {{PACKNUM(-1,47,47,-1),0},"getgid16", OK, RLONG, 0,},
    {{PACKNUM(-1,48,48,-1),0},"signal", OK, RLONG, 2,
     {
         {0, sizeof(int), SYSARG_INLINED, DRSYS_TYPE_SIGNED_INT, .arg_name = "sig"},
         {1, sizeof(void *), SYSARG_INLINED, DRSYS_TYPE_POINTER, .arg_name = "handler"},
     }
    },
    {{PACKNUM(-1,49,49,-1),0},"geteuid16", OK, RLONG, 0,},
    {{PACKNUM(-1,50,50,-1),0},"getegid16", OK, RLONG, 0,},
    {{PACKNUM(163,51,51,SYS_acct),0},"acct", OK, RLONG, 1,
     {
         {0,0, R|CT, CSTRING, .arg_name = "name"},
     }
    },
    {{PACKNUM(-1,52,52,SYS_umount2),0},"umount2", OK, RLONG, 2,
     {
         {0,0, R|CT, CSTRING, .arg_name = "name"},
         {1, sizeof(int), SYSARG_INLINED, DRSYS_TYPE_SIGNED_INT, .arg_name = "flags"},
     }
    },
    {{PACKNUM(-1,53,53,-1),0},"ni_syscall", OK, RLONG, 0,},
    {{PACKNUM(16,54,54,SYS_ioctl),0},"ioctl", OK|SYSINFO_SECONDARY_TABLE, RLONG, 3,
     {
         {1, .arg_name = "cmd"}  /* ioctl request number */
     }, (drsys_sysnum_t*)syscall_ioctl_info
    },
    {{PACKNUM(72,55,55,SYS_fcntl),0},"fcntl", OK, RLONG, 2,
     {
         /*special-cased: 3rd arg not always required*/
         {0, sizeof(unsigned int), SYSARG_INLINED, DRSYS_TYPE_UNSIGNED_INT, .arg_name = "fd"},
         {1, sizeof(unsigned int), SYSARG_INLINED, DRSYS_TYPE_UNSIGNED_INT, .arg_name = "cmd"},
     }
    },
    {{PACKNUM(-1,56,56,-1),0},"ni_syscall", OK, RLONG, 0,},
    {{PACKNUM(109,57,57,SYS_setpgid),0},"setpgid", OK, RLONG, 2,
     {
         {0, sizeof(pid_t), SYSARG_INLINED, DRSYS_TYPE_SIGNED_INT, .arg_name = "pid"},
         {1, sizeof(pid_t), SYSARG_INLINED, DRSYS_TYPE_SIGNED_INT, .arg_name = "pgid"},
     }
    },
    {{PACKNUM(-1,58,58,-1),0},"ni_syscall", OK, RLONG, 0,},
    {{PACKNUM(-1,59,59,-1),0},"olduname", OK, RLONG, 1,
     {
         {0, sizeof(void *), SYSARG_INLINED, DRSYS_TYPE_POINTER, .arg_name = "name"},
     }
    },
    {{PACKNUM(95,60,60,SYS_umask),0},"umask", OK, RLONG, 1,
     {
         {0, sizeof(int), SYSARG_INLINED, DRSYS_TYPE_SIGNED_INT, .arg_name = "mask"},
     }
    },
    {{PACKNUM(161,61,61,SYS_chroot),0},"chroot", OK, RLONG, 1,
     {
         {0,0, R|CT, CSTRING, .arg_name = "filename"},
     }
    },
#ifdef ANDROID
    /* XXX i#1850: no ustat?  Not in my NDK 21 headers. */
    {{PACKNUM(136,62,62,-1),0},"ustat", UNKNOWN, RLONG, 2,},
#else
    {{PACKNUM(136,62,62,-1),0},"ustat", OK, RLONG, 2,
     {
         {0, sizeof(unsigned int), SYSARG_INLINED, DRSYS_TYPE_UNSIGNED_INT, .arg_name = "dev"},
         {1, sizeof(struct ustat), W, .arg_name = "ubuf"},
     }
    },
#endif
    {{PACKNUM(33,63,63,-1),0},"dup2", OK, RLONG, 2,
     {
         {0, sizeof(unsigned int), SYSARG_INLINED, DRSYS_TYPE_UNSIGNED_INT, .arg_name = "oldfd"},
         {1, sizeof(unsigned int), SYSARG_INLINED, DRSYS_TYPE_UNSIGNED_INT, .arg_name = "newfd"},
     }
    },
    {{PACKNUM(110,64,64,SYS_getppid),0},"getppid", OK, RLONG, 0,},
    {{PACKNUM(111,65,65,-1),0},"getpgrp", OK, RLONG, 0,},
    {{PACKNUM(112,66,66,SYS_setsid),0},"setsid", OK, RLONG, 0,},
    {{PACKNUM(-1,67,67,-1),0},"sigaction", OK, RLONG, 3,
     {
         /*XXX type: {{1, sizeof(struct old_sigaction), W},
          *             {2, sizeof(struct old_sigaction), R},}*/
         {0, sizeof(int), SYSARG_INLINED, DRSYS_TYPE_SIGNED_INT, .arg_name = "sig"},
         {1, sizeof(void *), SYSARG_INLINED, DRSYS_TYPE_POINTER, .arg_name = "act"},
         {2, sizeof(void *), SYSARG_INLINED, DRSYS_TYPE_POINTER, .arg_name = "oact"},
     }
    },
    {{PACKNUM(-1,68,68,-1),0},"sgetmask", OK, RLONG, 0,},
    {{PACKNUM(-1,69,69,-1),0},"ssetmask", OK, RLONG, 1,
     {
         {0, sizeof(int), SYSARG_INLINED, DRSYS_TYPE_SIGNED_INT, .arg_name = "newmask"},
     }
    },
    {{PACKNUM(-1,70,70,-1),0},"setreuid16", OK, RLONG, 2,
     {
         {0, sizeof(__kernel_old_uid_t), SYSARG_INLINED, DRSYS_TYPE_UNSIGNED_INT, .arg_name = "ruid"},
         {1, sizeof(__kernel_old_uid_t), SYSARG_INLINED, DRSYS_TYPE_UNSIGNED_INT, .arg_name = "euid"},
     }
    },
    {{PACKNUM(-1,71,71,-1),0},"setregid16", OK, RLONG, 2,
     {
         {0, sizeof(__kernel_old_gid_t), SYSARG_INLINED, DRSYS_TYPE_UNSIGNED_INT, .arg_name = "rgid"},
         {1, sizeof(__kernel_old_gid_t), SYSARG_INLINED, DRSYS_TYPE_UNSIGNED_INT, .arg_name = "egid"},
     }
    },
    {{PACKNUM(-1,72,72,-1),0},"sigsuspend", OK, RLONG, 3,
     {
         {0, sizeof(int), SYSARG_INLINED, DRSYS_TYPE_SIGNED_INT, .arg_name = "unused1"},
         {1, sizeof(int), SYSARG_INLINED, DRSYS_TYPE_SIGNED_INT, .arg_name = "unused2"},
         {2, sizeof(unsigned long), SYSARG_INLINED, DRSYS_TYPE_UNSIGNED_INT, .arg_name = "mask"},
     }
    },
    {{PACKNUM(-1,73,73,-1),0},"sigpending", OK, RLONG, 1,
     {
         /*XXX type: {{0, sizeof(old_sigset_t), W},}*/
         {0, sizeof(void *), SYSARG_INLINED, DRSYS_TYPE_POINTER, .arg_name = "uset"},
     }
    },
    {{PACKNUM(170,74,74,SYS_sethostname),0},"sethostname", OK, RLONG, 2,
     {
         {0, -1, R, .arg_name = "name"},
         {1, sizeof(int), SYSARG_INLINED, DRSYS_TYPE_SIGNED_INT, .arg_name = "len"},
     }
    },
    {{PACKNUM(160,75,75,SYS_setrlimit),0},"setrlimit", OK, RLONG, 2,
     {
         {0, sizeof(unsigned int), SYSARG_INLINED, DRSYS_TYPE_UNSIGNED_INT, .arg_name = "resource"},
         {1, sizeof(struct rlimit), R, .arg_name = "rlim"},
     }
    },
    {{PACKNUM(-1,76,76,-1),0},"old_getrlimit", OK, RLONG, 2,
     {
         {0, sizeof(unsigned int), SYSARG_INLINED, DRSYS_TYPE_UNSIGNED_INT, .arg_name = "resource"},
         {1, sizeof(struct rlimit), W, .arg_name = "rlim"},
     }
    },
    {{PACKNUM(98,77,77,SYS_getrusage),0},"getrusage", OK, RLONG, 2,
     {
         {0, sizeof(int), SYSARG_INLINED, DRSYS_TYPE_SIGNED_INT, .arg_name = "who"},
         {1, sizeof(struct rusage), W, .arg_name = "ru"},
     }
    },
    {{PACKNUM(96,78,78,SYS_gettimeofday),0},"gettimeofday", OK, RLONG, 2,
     {
         {0, sizeof(struct timeval), W, .arg_name = "tv"},
         {1, sizeof(struct timezone), W, .arg_name = "tz"},
     }
    },
    {{PACKNUM(164,79,79,SYS_settimeofday),0},"settimeofday", OK, RLONG, 2,
     {
         {0, sizeof(struct timeval), R, .arg_name = "tv"},
         {1, sizeof(struct timezone), R, .arg_name = "tz"},
     }
    },
    {{PACKNUM(-1,80,80,-1),0},"getgroups16", OK, RLONG, 2,
     {
         /* XXX how encode these: {{1, ARG1 * sizeof(vki_old_gid_t), W},
          *                          {1, RES * sizeof(vki_old_gid_t), W},}
          */
         {0, sizeof(int), SYSARG_INLINED, DRSYS_TYPE_SIGNED_INT, .arg_name = "gidsetsize"},
         {1, sizeof(void *), SYSARG_INLINED, DRSYS_TYPE_POINTER, .arg_name = "grouplist"},
     }
    },
    {{PACKNUM(-1,81,81,-1),0},"setgroups16", OK, RLONG, 2,
     {
         /* XXX how encode these:{{1, ARG1 * sizeof(vki_old_gid_t), R},}*/
         {0, sizeof(int), SYSARG_INLINED, DRSYS_TYPE_SIGNED_INT, .arg_name = "gidsetsize"},
         {1, sizeof(void *), SYSARG_INLINED, DRSYS_TYPE_POINTER, .arg_name = "grouplist"},
     }
    },
    {{PACKNUM(-1,82,82,-1),0},"old_select", OK, RLONG, /*XXX*/},
    {{PACKNUM(88,83,83,-1),0},"symlink", OK, RLONG, 2,
     {
         {0,0, R|CT, CSTRING, .arg_name = "oldname"},
         {1,0, R|CT, CSTRING, .arg_name = "newname"},
     }
    },
#if !defined(SYS) && !defined(AARCH64)
    {{PACKNUM(-1,84,84,-1),0},"lstat", OK, RLONG, 2,
     {
         {0,0, R|CT, CSTRING, .arg_name = "filename"},
         {1, sizeof(struct __old_kernel_stat), W, .arg_name = "statbuf"},
     }
    },
#endif
    {{PACKNUM(6,-1,-1,-1),0},"lstat", OK, RLONG, 2,
     {
         {0,0, R|CT, CSTRING, .arg_name = "filename"},
         {1, sizeof(struct stat), W, .arg_name = "statbuf"},
     }
    },
    {{PACKNUM(89,85,85,-1),0},"readlink", OK, RLONG, 3,
     {
         {0,0, R|CT, CSTRING, .arg_name = "path"},
         {1, -2, W, .arg_name = "buf"},
         {1, RET, W},
         {2, sizeof(int), SYSARG_INLINED, DRSYS_TYPE_SIGNED_INT, .arg_name = "bufsiz"},
     }
    },
    {{PACKNUM(134,86,86,-1),0},"uselib", OK, RLONG, 1,
     {
         {0,0, R|CT, CSTRING, .arg_name = "library"},
     }
    },
    {{PACKNUM(167,87,87,SYS_swapon),0},"swapon", OK, RLONG, 2,
     {
         {0,0, R|CT, CSTRING, .arg_name = "specialfile"},
         {1, sizeof(int), SYSARG_INLINED, DRSYS_TYPE_SIGNED_INT, .arg_name = "swap_flags"},
     }
    },
    {{PACKNUM(169,88,88,SYS_reboot),0},"reboot", OK, RLONG, 4,
     {
         /*XXX: 3 is optional*/
         {0, sizeof(int), SYSARG_INLINED, DRSYS_TYPE_SIGNED_INT, .arg_name = "magic1"},
         {1, sizeof(int), SYSARG_INLINED, DRSYS_TYPE_SIGNED_INT, .arg_name = "magic2"},
         {2, sizeof(unsigned int), SYSARG_INLINED, DRSYS_TYPE_UNSIGNED_INT, .arg_name = "cmd"},
         {3, sizeof(void *), SYSARG_INLINED, DRSYS_TYPE_POINTER, .arg_name = "arg"},
     }
    },
    {{PACKNUM(-1,89,89,-1),0},"old_readdir", OK, RLONG, 3,
     {
         /*XXX type: {{1, sizeof(struct old_linux_dirent), W},}*/
         {0, sizeof(unsigned int), SYSARG_INLINED, DRSYS_TYPE_UNSIGNED_INT, .arg_name = "fd"},
         {1, sizeof(void *), SYSARG_INLINED, DRSYS_TYPE_POINTER, .arg_name = "dirent"},
         {2, sizeof(unsigned int), SYSARG_INLINED, DRSYS_TYPE_UNSIGNED_INT, .arg_name = "count"},
     }
    },
    {{PACKNUM(-1,90,90,-1),0},"mmap", OK, RLONG, /*XXX*/},
    {{PACKNUM(11,91,91,SYS_munmap),0},"munmap", OK, RLONG, 2,
     {
         {0, sizeof(unsigned long), SYSARG_INLINED, DRSYS_TYPE_UNSIGNED_INT, .arg_name = "addr"},
         {1, sizeof(size_t), SYSARG_INLINED, DRSYS_TYPE_UNSIGNED_INT, .arg_name = "len"},
     }
    },
    /* XXX i#822: for framework w/ inlined types we'll need separate x64 entries */
    {{PACKNUM(76,92,92,SYS_truncate),0},"truncate", OK, RLONG, 2,
     {
         {0,0, R|CT, CSTRING, .arg_name = "path"},
         {1, sizeof(long), SYSARG_INLINED, DRSYS_TYPE_SIGNED_INT, .arg_name = "length"},
     }
    },
    /* XXX i#822: for framework w/ inlined types we'll need separate x64 entries */
    {{PACKNUM(77,93,93,SYS_ftruncate),0},"ftruncate", OK, RLONG, 2,
     {
         {0, sizeof(unsigned int), SYSARG_INLINED, DRSYS_TYPE_UNSIGNED_INT, .arg_name = "fd"},
         {1, sizeof(off_t), SYSARG_INLINED, DRSYS_TYPE_SIGNED_INT, .arg_name = "length"},
     }
    },
    {{PACKNUM(91,94,94,SYS_fchmod),0},"fchmod", OK, RLONG, 2,
     {
         {0, sizeof(unsigned int), SYSARG_INLINED, DRSYS_TYPE_UNSIGNED_INT, .arg_name = "fd"},
         {1, sizeof(mode_t), SYSARG_INLINED, DRSYS_TYPE_UNSIGNED_INT, .arg_name = "mode"},
     }
    },
    {{PACKNUM(-1,95,95,-1),0},"fchown16", OK, RLONG, 3,
     {
         {0, sizeof(unsigned int), SYSARG_INLINED, DRSYS_TYPE_UNSIGNED_INT, .arg_name = "fd"},
         {1, sizeof(__kernel_old_uid_t), SYSARG_INLINED, DRSYS_TYPE_UNSIGNED_INT, .arg_name = "user"},
         {2, sizeof(__kernel_old_gid_t), SYSARG_INLINED, DRSYS_TYPE_UNSIGNED_INT, .arg_name = "group"},
     }
    },
    {{PACKNUM(140,96,96,SYS_getpriority),0},"getpriority", OK, RLONG, 2,
     {
         {0, sizeof(int), SYSARG_INLINED, DRSYS_TYPE_SIGNED_INT, .arg_name = "which"},
         {1, sizeof(int), SYSARG_INLINED, DRSYS_TYPE_SIGNED_INT, .arg_name = "who"},
     }
    },
    {{PACKNUM(141,97,97,SYS_setpriority),0},"setpriority", OK, RLONG, 3,
     {
         {0, sizeof(int), SYSARG_INLINED, DRSYS_TYPE_SIGNED_INT, .arg_name = "which"},
         {1, sizeof(int), SYSARG_INLINED, DRSYS_TYPE_SIGNED_INT, .arg_name = "who"},
         {2, sizeof(int), SYSARG_INLINED, DRSYS_TYPE_SIGNED_INT, .arg_name = "niceval"},
     }
    },
    {{PACKNUM(-1,98,98,-1),0},"ni_syscall", OK, RLONG, 0,},
    {{PACKNUM(137,99,99,SYS_statfs),0},"statfs", OK, RLONG, 2,
     {
         {0,0, R|CT, CSTRING, .arg_name = "pathname"},
         {1, sizeof(struct statfs), W, .arg_name = "buf"},
     }
    },
    {{PACKNUM(138,100,100,SYS_fstatfs),0},"fstatfs", OK, RLONG, 2,
     {
         {0, sizeof(unsigned int), SYSARG_INLINED, DRSYS_TYPE_UNSIGNED_INT, .arg_name = "fd"},
         {1, sizeof(struct statfs), W, .arg_name = "buf"},
     }
    },
    {{PACKNUM(173,101,101,-1),0},"ioperm", OK, RLONG, 3,
     {
         {0, sizeof(unsigned long), SYSARG_INLINED, DRSYS_TYPE_UNSIGNED_INT, .arg_name = "from"},
         {1, sizeof(unsigned long), SYSARG_INLINED, DRSYS_TYPE_UNSIGNED_INT, .arg_name = "num"},
         {2, sizeof(int), SYSARG_INLINED, DRSYS_TYPE_SIGNED_INT, .arg_name = "turn_on"},
     }
    },
    {{PACKNUM(-1,102,102,-1),0},"socketcall", OK, RLONG, 2,
     {
         /* special-cased below */
         {0, sizeof(int), SYSARG_INLINED, DRSYS_TYPE_SIGNED_INT, .arg_name = "call"},
         {1, sizeof(void *), SYSARG_INLINED, DRSYS_TYPE_POINTER, .arg_name = "args"},
     }
    },
    {{PACKNUM(103,103,103,SYS_syslog),0},"syslog", OK, RLONG, 3,
     {
         {0, sizeof(int), SYSARG_INLINED, DRSYS_TYPE_SIGNED_INT, .arg_name = "type"},
         {1, -2, W, .arg_name = "buf"},
         {2, sizeof(int), SYSARG_INLINED, DRSYS_TYPE_SIGNED_INT, .arg_name = "len"},
     }
    },
    {{PACKNUM(38,104,104,SYS_setitimer),0},"setitimer", OK, RLONG, 3,
     {
         {0, sizeof(int), SYSARG_INLINED, DRSYS_TYPE_SIGNED_INT, .arg_name = "which"},
         {1, sizeof(struct itimerval), R, .arg_name = "value"},
         {2, sizeof(struct itimerval), W, .arg_name = "ovalue"},
     }
    },
    {{PACKNUM(36,105,105,SYS_getitimer),0},"getitimer", OK, RLONG, 2,
     {
         {0, sizeof(int), SYSARG_INLINED, DRSYS_TYPE_SIGNED_INT, .arg_name = "which"},
         {1, sizeof(struct itimerval), W, .arg_name = "value"},
     }
    },
    {{PACKNUM(-1,106,106,-1),0},"newstat", OK, RLONG, 2,
     {
         {0,0, R|CT, CSTRING, .arg_name = "filename"},
         {1, sizeof(struct stat), W, .arg_name = "statbuf"},
     }
    },
    {{PACKNUM(-1,107,107,-1),0},"newlstat", OK, RLONG, 2,
     {
         {0,0, R|CT, CSTRING, .arg_name = "filename"},
         {1, sizeof(struct stat), W, .arg_name = "statbuf"},
     }
    },
    {{PACKNUM(-1,108,108,-1),0},"newfstat", OK, RLONG, 2,
     {
         {0, sizeof(unsigned int), SYSARG_INLINED, DRSYS_TYPE_UNSIGNED_INT, .arg_name = "fd"},
         {1, sizeof(struct stat), W, .arg_name = "statbuf"},
     }
    },
    {{PACKNUM(63,109,109,SYS_uname),0},"uname", OK, RLONG, 1,
     {
         {0, sizeof(struct utsname), W, .arg_name = "name"},
     }
    },
    {{PACKNUM(172,110,110,-1),0},"iopl", OK, RLONG, 1,
     {
         {0, sizeof(unsigned int), SYSARG_INLINED, DRSYS_TYPE_UNSIGNED_INT, .arg_name = "level"},
     }
    },
    {{PACKNUM(153,111,111,SYS_vhangup),0},"vhangup", OK, RLONG, 0,},
    {{PACKNUM(-1,112,112,-1),0},"ni_syscall", OK, RLONG, 0,},
    {{PACKNUM(-1,113,113,-1),0},"vm86old", OK, RLONG, 1,
     {
         {0, sizeof(void *), SYSARG_INLINED, DRSYS_TYPE_POINTER, .arg_name = "user_vm86"},
     }
    },
    {{PACKNUM(61,114,114,SYS_wait4),0},"wait4", OK, RLONG, 4,
     {
         {0, sizeof(pid_t), SYSARG_INLINED, DRSYS_TYPE_SIGNED_INT, .arg_name = "upid"},
         {1, sizeof(int), W, .arg_name = "stat_addr"},
         {2, sizeof(int), SYSARG_INLINED, DRSYS_TYPE_SIGNED_INT, .arg_name = "options"},
         {3, sizeof(struct rusage), W, .arg_name = "ru"},
     }
    },
    {{PACKNUM(168,115,115,SYS_swapoff),0},"swapoff", OK, RLONG, 1,
     {
         {0,0, R|CT, CSTRING, .arg_name = "specialfile"},
     }
    },
    {{PACKNUM(99,116,116,SYS_sysinfo),0},"sysinfo", OK, RLONG, 1,
     {
         {0, sizeof(struct sysinfo), W, .arg_name = "info"},
     }
    },
    {{PACKNUM(-1,117,117,-1),0},"ipc", OK, RLONG, 1,
     {
         /* special-cased below */
         {0, sizeof(unsigned int), SYSARG_INLINED, DRSYS_TYPE_UNSIGNED_INT, .arg_name = "call"},
     }
    },
    {{PACKNUM(74,118,118,SYS_fsync),0},"fsync", OK, RLONG, 1,
     {
         {0, sizeof(unsigned int), SYSARG_INLINED, DRSYS_TYPE_UNSIGNED_INT, .arg_name = "fd"},
     }
    },
    {{PACKNUM(-1,119,119,-1),0},"sigreturn", OK, RLONG, 0},
    {{PACKNUM(56,120,120,SYS_clone),0},"clone", OK, RLONG, 2,
     {
         /* 3 params added in later kernels special-cased */
         {0, sizeof(unsigned long), SYSARG_INLINED, DRSYS_TYPE_UNSIGNED_INT, .arg_name = "clone_flags"},
         {1, sizeof(unsigned long), SYSARG_INLINED, DRSYS_TYPE_UNSIGNED_INT, .arg_name = "newsp"},
     }
    },
    {{PACKNUM(171,121,121,SYS_setdomainname),0},"setdomainname", OK, RLONG, 2,
     {
         {0, -1, R, .arg_name = "name"},
         {1, sizeof(int), SYSARG_INLINED, DRSYS_TYPE_SIGNED_INT, .arg_name = "len"},
     }
    },
    {{PACKNUM(-1,122,122,-1),0},"newuname", OK, RLONG, 1,
     {
         {0, sizeof(struct new_utsname), W, .arg_name = "name"},
     }
    },
    {{PACKNUM(154,123,123,-1),0},"modify_ldt", OK, RLONG, 3,
     {
         {0, sizeof(int), SYSARG_INLINED, DRSYS_TYPE_SIGNED_INT, .arg_name = "func"},
         {1, sizeof(void *), SYSARG_INLINED, DRSYS_TYPE_POINTER, .arg_name = "ptr"},
         {2, sizeof(unsigned long), SYSARG_INLINED, DRSYS_TYPE_UNSIGNED_INT, .arg_name = "bytecount"},
     }
    },
    {{PACKNUM(159,124,124,SYS_adjtimex),0},"adjtimex", OK, RLONG, 1,
     {
         {0, sizeof(struct timex), R, .arg_name = "txc_p"},
     }
    },
    {{PACKNUM(10,125,125,SYS_mprotect),0},"mprotect", OK, RLONG, 3,
     {
         {0, sizeof(unsigned long), SYSARG_INLINED, DRSYS_TYPE_UNSIGNED_INT, .arg_name = "start"},
         {1, sizeof(size_t), SYSARG_INLINED, DRSYS_TYPE_UNSIGNED_INT, .arg_name = "len"},
         {2, sizeof(unsigned long), SYSARG_INLINED, DRSYS_TYPE_UNSIGNED_INT, .arg_name = "prot"},
     }
    },
    {{PACKNUM(-1,126,126,-1),0},"sigprocmask", OK, RLONG, 3,
     {
         /*XXX type: {{1, sizeof(old_sigset_t), R}, {2, sizeof(old_sigset_t), W},}*/
         {0, sizeof(int), SYSARG_INLINED, DRSYS_TYPE_SIGNED_INT, .arg_name = "how"},
         {1, sizeof(void *), SYSARG_INLINED, DRSYS_TYPE_POINTER, .arg_name = "nset"},
         {2, sizeof(void *), SYSARG_INLINED, DRSYS_TYPE_POINTER, .arg_name = "oset"},
     }
    },
    {{PACKNUM(-1,127,127,-1),0},"ni_syscall", OK, RLONG, 0,},
    {{PACKNUM(175,128,128,SYS_init_module),0},"init_module", OK, RLONG, 3,
     {
         {0, -1, R, .arg_name = "umod"},
         {1, sizeof(unsigned long), SYSARG_INLINED, DRSYS_TYPE_UNSIGNED_INT, .arg_name = "len"},
         {2,0, R|CT, CSTRING, .arg_name = "uargs"},
     }
    },
    {{PACKNUM(176,129,129,SYS_delete_module),0},"delete_module", OK, RLONG, 2,
     {
         {0,0, R|CT, CSTRING, .arg_name = "name_user"},
         {1, sizeof(unsigned int), SYSARG_INLINED, DRSYS_TYPE_UNSIGNED_INT, .arg_name = "flags"},
     }
    },
    {{PACKNUM(-1,130,130,-1),0},"ni_syscall", OK, RLONG, 0,},
    {{PACKNUM(179,131,131,SYS_quotactl),0},"quotactl", OK, RLONG, 4,
     {
         /* XXX: #3 varies */
         {0, sizeof(unsigned int), SYSARG_INLINED, DRSYS_TYPE_UNSIGNED_INT, .arg_name = "cmd"},
         {1,0, R|CT, CSTRING, .arg_name = "special"},
         {2, sizeof(unsigned int), SYSARG_INLINED, DRSYS_TYPE_UNSIGNED_INT, .arg_name = "id"},
         {3, sizeof(void *), SYSARG_INLINED, DRSYS_TYPE_POINTER, .arg_name = "addr"},
     }
    },
    {{PACKNUM(121,132,132,SYS_getpgid),0},"getpgid", OK, RLONG, 1,
     {
         {0, sizeof(pid_t), SYSARG_INLINED, DRSYS_TYPE_SIGNED_INT, .arg_name = "pid"},
     }
    },
    {{PACKNUM(81,133,133,SYS_fchdir),0},"fchdir", OK, RLONG, 1,
     {
         {0, sizeof(unsigned int), SYSARG_INLINED, DRSYS_TYPE_UNSIGNED_INT, .arg_name = "fd"},
     }
    },
    {{PACKNUM(-1,134,134,-1),0},"bdflush", OK, RLONG, 2,
     {
         {0, sizeof(int), SYSARG_INLINED, DRSYS_TYPE_SIGNED_INT, .arg_name = "func"},
         {1, sizeof(long), SYSARG_INLINED, DRSYS_TYPE_SIGNED_INT, .arg_name = "data"},
     }
    },
    {{PACKNUM(139,135,135,-1),0},"sysfs", OK, RLONG, 3,
     {
         {0, sizeof(int), SYSARG_INLINED, DRSYS_TYPE_SIGNED_INT, .arg_name = "option"},
         {1, sizeof(unsigned long), SYSARG_INLINED, DRSYS_TYPE_UNSIGNED_INT, .arg_name = "arg1"},
         {2, sizeof(unsigned long), SYSARG_INLINED, DRSYS_TYPE_UNSIGNED_INT, .arg_name = "arg2"},
     }
    },
    {{PACKNUM(135,136,136,SYS_personality),0},"personality", OK, RLONG, 1,
     {
         {0, sizeof(unsigned int), SYSARG_INLINED, DRSYS_TYPE_UNSIGNED_INT, .arg_name = "personality"},
     }
    },
    {{PACKNUM(-1,137,137,-1),0},"ni_syscall", OK, RLONG, 0,},
    {{PACKNUM(-1,138,138,-1),0},"setfsuid16", OK, RLONG, 1,
     {
         {0, sizeof(__kernel_old_uid_t), SYSARG_INLINED, DRSYS_TYPE_UNSIGNED_INT, .arg_name = "uid"},
     }
    },
    {{PACKNUM(-1,139,139,-1),0},"setfsgid16", OK, RLONG, 1,
     {
         {0, sizeof(__kernel_old_gid_t), SYSARG_INLINED, DRSYS_TYPE_UNSIGNED_INT, .arg_name = "gid"},
     }
    },
    {{PACKNUM(-1,140,140,-1),0},"llseek", OK, RLONG, 5,
     {
         {0, sizeof(unsigned int), SYSARG_INLINED, DRSYS_TYPE_UNSIGNED_INT, .arg_name = "fd"},
         {1, sizeof(unsigned long), SYSARG_INLINED, DRSYS_TYPE_UNSIGNED_INT, .arg_name = "offset_high"},
         {2, sizeof(unsigned long), SYSARG_INLINED, DRSYS_TYPE_UNSIGNED_INT, .arg_name = "offset_low"},
         {3, sizeof(loff_t), W, .arg_name = "result"},
         {4, sizeof(unsigned int), SYSARG_INLINED, DRSYS_TYPE_UNSIGNED_INT, .arg_name = "whence"},
     }
    },
    {{PACKNUM(78,141,141,-1),0},"getdents", OK, RLONG, 3,
     {
         {0, sizeof(unsigned int), SYSARG_INLINED, DRSYS_TYPE_UNSIGNED_INT, .arg_name = "fd"},
         {1, -2, W, .arg_name = "dirent"},
         {1, RET, W},
         {2, sizeof(unsigned int), SYSARG_INLINED, DRSYS_TYPE_UNSIGNED_INT, .arg_name = "count"},
     }
    },
    {{PACKNUM(23,142,142,-1),0},"select", OK, RLONG, 5,
     {
         /* special-cased below */
         {0, sizeof(int), SYSARG_INLINED, DRSYS_TYPE_SIGNED_INT, .arg_name = "n"},
         {1, sizeof(void *), SYSARG_INLINED, DRSYS_TYPE_POINTER, .arg_name = "inp"},
         {2, sizeof(void *), SYSARG_INLINED, DRSYS_TYPE_POINTER, .arg_name = "outp"},
         {3, sizeof(void *), SYSARG_INLINED, DRSYS_TYPE_POINTER, .arg_name = "exp"},
         {4, sizeof(void *), SYSARG_INLINED, DRSYS_TYPE_POINTER, .arg_name = "tvp"},
     }
    },
    {{PACKNUM(73,143,143,SYS_flock),0},"flock", OK, RLONG, 2,
     {
         {0, sizeof(unsigned int), SYSARG_INLINED, DRSYS_TYPE_UNSIGNED_INT, .arg_name = "fd"},
         {1, sizeof(unsigned int), SYSARG_INLINED, DRSYS_TYPE_UNSIGNED_INT, .arg_name = "cmd"},
     }
    },
    {{PACKNUM(26,144,144,SYS_msync),0},"msync", OK, RLONG, 3,
     {
         {0, -1, R, .arg_name = "start"},
         {1, sizeof(size_t), SYSARG_INLINED, DRSYS_TYPE_UNSIGNED_INT, .arg_name = "len"},
         {2, sizeof(int), SYSARG_INLINED, DRSYS_TYPE_SIGNED_INT, .arg_name = "flags"},
     }
    },
    {{PACKNUM(19,145,145,SYS_readv),0},"readv", OK, RLONG, 3,
     {
         /* XXX 1, ARG3 * sizeof(struct vki_iovec), R, 1,
            ****** special-case:  (Addr)vec[i].iov_base, nReadThisBuf, R, */
         {0, sizeof(unsigned long), SYSARG_INLINED, DRSYS_TYPE_UNSIGNED_INT, .arg_name = "fd"},
         {1, sizeof(void *), SYSARG_INLINED, DRSYS_TYPE_POINTER, .arg_name = "vec"},
         {2, sizeof(unsigned long), SYSARG_INLINED, DRSYS_TYPE_UNSIGNED_INT, .arg_name = "vlen"},
     }
    },
    {{PACKNUM(20,146,146,SYS_writev),0},"writev", OK, RLONG, 3,
     {
         /* XXX 1, ARG3 * sizeof(struct vki_iovec), R, 1,
          * ****** special-case:  "writev(vector[...])", OK, RLONG, (Addr)vec[i].iov_base,
          * vec[i].iov_len, R,
          */
         {0, sizeof(unsigned long), SYSARG_INLINED, DRSYS_TYPE_UNSIGNED_INT, .arg_name = "fd"},
         {1, sizeof(void *), SYSARG_INLINED, DRSYS_TYPE_POINTER, .arg_name = "vec"},
         {2, sizeof(unsigned long), SYSARG_INLINED, DRSYS_TYPE_UNSIGNED_INT, .arg_name = "vlen"},
     }
    },
    {{PACKNUM(124,147,147,SYS_getsid),0},"getsid", OK, RLONG, 1,
     {
         {0, sizeof(pid_t), SYSARG_INLINED, DRSYS_TYPE_SIGNED_INT, .arg_name = "pid"},
     }
    },
    {{PACKNUM(75,148,148,SYS_fdatasync),0},"fdatasync", OK, RLONG, 1,
     {
         {0, sizeof(unsigned int), SYSARG_INLINED, DRSYS_TYPE_UNSIGNED_INT, .arg_name = "fd"},
     }
    },
    {{PACKNUM(156,149,149,-1),0},"_sysctl", OK, RLONG, 1,
     {
         {0, sizeof(struct __sysctl_args), R, .arg_name = "args"},
     }
    }, /*special-cased*/
    {{PACKNUM(149,150,150,SYS_mlock),0},"mlock", OK, RLONG, 2,
     {
         {0, sizeof(unsigned long), SYSARG_INLINED, DRSYS_TYPE_UNSIGNED_INT, .arg_name = "start"},
         {1, sizeof(size_t), SYSARG_INLINED, DRSYS_TYPE_UNSIGNED_INT, .arg_name = "len"},
     }
    },
    {{PACKNUM(150,151,151,SYS_munlock),0},"munlock", OK, RLONG, 2,
     {
         {0, sizeof(unsigned long), SYSARG_INLINED, DRSYS_TYPE_UNSIGNED_INT, .arg_name = "start"},
         {1, sizeof(size_t), SYSARG_INLINED, DRSYS_TYPE_UNSIGNED_INT, .arg_name = "len"},
     }
    },
    {{PACKNUM(151,152,152,SYS_mlockall),0},"mlockall", OK, RLONG, 1,
     {
         {0, sizeof(int), SYSARG_INLINED, DRSYS_TYPE_SIGNED_INT, .arg_name = "flags"},
     }
    },
    {{PACKNUM(152,153,153,SYS_munlockall),0},"munlockall", OK, RLONG, 0,},
    {{PACKNUM(142,154,154,SYS_sched_setparam),0},"sched_setparam", OK, RLONG, 2,
     {
         {0, sizeof(pid_t), SYSARG_INLINED, DRSYS_TYPE_SIGNED_INT, .arg_name = "pid"},
         {1, sizeof(struct sched_param), R, .arg_name = "param"},
     }
    },
    {{PACKNUM(143,155,155,SYS_sched_getparam),0},"sched_getparam", OK, RLONG, 2,
     {
         {0, sizeof(pid_t), SYSARG_INLINED, DRSYS_TYPE_SIGNED_INT, .arg_name = "pid"},
         {1, sizeof(struct sched_param), W, .arg_name = "param"},
     }
    },
    {{PACKNUM(144,156,156,SYS_sched_setscheduler),0},"sched_setscheduler", OK, RLONG,
      3,
     {
         {0, sizeof(pid_t), SYSARG_INLINED, DRSYS_TYPE_SIGNED_INT, .arg_name = "pid"},
         {1, sizeof(int), SYSARG_INLINED, DRSYS_TYPE_SIGNED_INT, .arg_name = "policy"},
         {2, sizeof(struct sched_param), R, .arg_name = "param"},
     }
    },
    {{PACKNUM(145,157,157,SYS_sched_getscheduler),0},"sched_getscheduler", OK, RLONG,
      1,
     {
         {0, sizeof(pid_t), SYSARG_INLINED, DRSYS_TYPE_SIGNED_INT, .arg_name = "pid"},
     }
    },
    {{PACKNUM(24,158,158,SYS_sched_yield),0},"sched_yield", OK, RLONG, 0,},
    {{PACKNUM(146,159,159,SYS_sched_get_priority_max),0},"sched_get_priority_max", OK,
      RLONG, 1,
     {
         {0, sizeof(int), SYSARG_INLINED, DRSYS_TYPE_SIGNED_INT, .arg_name = "policy"},
     }
    },
    {{PACKNUM(147,160,160,SYS_sched_get_priority_min),0},"sched_get_priority_min", OK,
      RLONG, 1,
     {
         {0, sizeof(int), SYSARG_INLINED, DRSYS_TYPE_SIGNED_INT, .arg_name = "policy"},
     }
    },
    {{PACKNUM(148,161,161,SYS_sched_rr_get_interval),0},"sched_rr_get_interval", OK,
      RLONG, 2,
     {
         /* XXX  1, sizeof(struct timespec), U, */
         {0, sizeof(pid_t), SYSARG_INLINED, DRSYS_TYPE_SIGNED_INT, .arg_name = "pid"},
         {1, sizeof(void *), SYSARG_INLINED, DRSYS_TYPE_POINTER, .arg_name = "interval"},
     }
    },
    {{PACKNUM(35,162,162,SYS_nanosleep),0},"nanosleep", OK, RLONG, 2,
     {
         {0, sizeof(struct timespec), R, .arg_name = "rqtp"},
         {1, sizeof(struct timespec), W, .arg_name = "rmtp"},
     }
    },
    {{PACKNUM(25,163,163,SYS_mremap),0},"mremap", OK, RLONG, 4,
     {
         /* 5th arg is conditional so special-cased below */
         {0, sizeof(unsigned long), SYSARG_INLINED, DRSYS_TYPE_UNSIGNED_INT, .arg_name = "addr"},
         {1, sizeof(unsigned long), SYSARG_INLINED, DRSYS_TYPE_UNSIGNED_INT, .arg_name = "old_len"},
         {2, sizeof(unsigned long), SYSARG_INLINED, DRSYS_TYPE_UNSIGNED_INT, .arg_name = "new_len"},
         {3, sizeof(unsigned long), SYSARG_INLINED, DRSYS_TYPE_UNSIGNED_INT, .arg_name = "flags"},
     }
    },
    {{PACKNUM(-1,164,164,-1),0},"setresuid16", OK, RLONG, 3,
     {
         {0, sizeof(__kernel_old_uid_t), SYSARG_INLINED, DRSYS_TYPE_UNSIGNED_INT, .arg_name = "ruid"},
         {1, sizeof(__kernel_old_uid_t), SYSARG_INLINED, DRSYS_TYPE_UNSIGNED_INT, .arg_name = "euid"},
         {2, sizeof(__kernel_old_uid_t), SYSARG_INLINED, DRSYS_TYPE_UNSIGNED_INT, .arg_name = "suid"},
     }
    },
    {{PACKNUM(-1,165,165,-1),0},"getresuid16", OK, RLONG, 3,
     {
         /*XXX type: {{0, sizeof(old_uid_t), W}, {1, sizeof(old_uid_t), W},
          *             {2, sizeof(old_uid_t), W},}*/
         {0, sizeof(void *), SYSARG_INLINED, DRSYS_TYPE_POINTER, .arg_name = "ruidp"},
         {1, sizeof(void *), SYSARG_INLINED, DRSYS_TYPE_POINTER, .arg_name = "euidp"},
         {2, sizeof(void *), SYSARG_INLINED, DRSYS_TYPE_POINTER, .arg_name = "suidp"},
     }
    },
    {{PACKNUM(-1,166,166,-1),0},"vm86", OK, RLONG, 2,
     {
         {0, sizeof(unsigned long), SYSARG_INLINED, DRSYS_TYPE_UNSIGNED_INT, .arg_name = "cmd"},
         {1, sizeof(unsigned long), SYSARG_INLINED, DRSYS_TYPE_UNSIGNED_INT, .arg_name = "arg"},
     }
    },
    {{PACKNUM(-1,167,167,-1),0},"ni_syscall", OK, RLONG, 0,},
    {{PACKNUM(7,168,168,-1),0},"poll", OK, RLONG, 3,
     {
         /* special-cased below */
         {0, sizeof(void *), SYSARG_INLINED, DRSYS_TYPE_POINTER, .arg_name = "ufds"},
         {1, sizeof(unsigned int), SYSARG_INLINED, DRSYS_TYPE_UNSIGNED_INT, .arg_name = "nfds"},
         {2, sizeof(int), SYSARG_INLINED, DRSYS_TYPE_SIGNED_INT, .arg_name = "timeout_msecs"},
     }
    },
    {{PACKNUM(180,169,169,SYS_nfsservctl),0},"nfsservctl", OK, RLONG, 3,
     {
         /* Removed in Linux 3.1. */
         /* XXX 1, sizeof(struct nfsctl_arg), U, 2, sizeof(void), U, */
         {0, sizeof(int), SYSARG_INLINED, DRSYS_TYPE_SIGNED_INT, .arg_name = "cmd"},
         {1, sizeof(void *), SYSARG_INLINED, DRSYS_TYPE_POINTER, .arg_name = "arg"},
         {2, sizeof(void *), SYSARG_INLINED, DRSYS_TYPE_POINTER, .arg_name = "res"},
     }
    },
    {{PACKNUM(-1,170,170,-1),0},"setresgid16", OK, RLONG, 3,
     {
         {0, sizeof(__kernel_old_gid_t), SYSARG_INLINED, DRSYS_TYPE_UNSIGNED_INT, .arg_name = "rgid"},
         {1, sizeof(__kernel_old_gid_t), SYSARG_INLINED, DRSYS_TYPE_UNSIGNED_INT, .arg_name = "egid"},
         {2, sizeof(__kernel_old_gid_t), SYSARG_INLINED, DRSYS_TYPE_UNSIGNED_INT, .arg_name = "sgid"},
     }
    },
    {{PACKNUM(-1,171,171,-1),0},"getresgid16", OK, RLONG, 3,
     {
         /*XXX type: {{0, sizeof(old_gid_t), W}, {1, sizeof(old_gid_t), W},
          * {2, sizeof(old_gid_t), W},}*/
         {0, sizeof(void *), SYSARG_INLINED, DRSYS_TYPE_POINTER, .arg_name = "rgidp"},
         {1, sizeof(void *), SYSARG_INLINED, DRSYS_TYPE_POINTER, .arg_name = "egidp"},
         {2, sizeof(void *), SYSARG_INLINED, DRSYS_TYPE_POINTER, .arg_name = "sgidp"},
     }
    },
    {{PACKNUM(157,172,172,SYS_prctl),0},"prctl", OK, RLONG, 1,
     {
         /* special-cased below */
         {0, sizeof(int), SYSARG_INLINED, DRSYS_TYPE_SIGNED_INT, .arg_name = "option"},
     }
    },
    {{PACKNUM(15,173,173,SYS_rt_sigreturn),0},"rt_sigreturn", OK, RLONG, 0},
    {{PACKNUM(13,174,174,SYS_rt_sigaction),0},"rt_sigaction", OK, RLONG, 4,
     {
         /*1 is special-cased below*/
         {0, sizeof(int), SYSARG_INLINED, DRSYS_TYPE_SIGNED_INT, .arg_name = "sig"},
         {1, sizeof(void *), SYSARG_INLINED, DRSYS_TYPE_POINTER, .arg_name = "act"},
         {2, sizeof(kernel_sigaction_t), W, .arg_name = "oact"},
         {3, sizeof(size_t), SYSARG_INLINED, DRSYS_TYPE_UNSIGNED_INT, .arg_name = "sigsetsize"},
     }
    },
    {{PACKNUM(14,175,175,SYS_rt_sigprocmask),0},"rt_sigprocmask", OK, RLONG, 4,
     {
         {0, sizeof(int), SYSARG_INLINED, DRSYS_TYPE_SIGNED_INT, .arg_name = "how"},
         {1, sizeof(kernel_sigset_t), R, .arg_name = "nset"},
         {2, sizeof(kernel_sigset_t), W, .arg_name = "oset"},
         {3, sizeof(size_t), SYSARG_INLINED, DRSYS_TYPE_UNSIGNED_INT, .arg_name = "sigsetsize"},
     }
    },
    {{PACKNUM(127,176,176,SYS_rt_sigpending),0},"rt_sigpending", OK, RLONG, 2,
     {
         {0, sizeof(kernel_sigset_t), W, .arg_name = "uset"},
         {1, sizeof(size_t), SYSARG_INLINED, DRSYS_TYPE_UNSIGNED_INT, .arg_name = "sigsetsize"},
     }
    },
    {{PACKNUM(128,177,177,SYS_rt_sigtimedwait),0},"rt_sigtimedwait", OK, RLONG, 4,
     {
         {0, sizeof(kernel_sigset_t), R, .arg_name = "uthese"},
         {1, sizeof(siginfo_t), W, .arg_name = "uinfo"},
         {2, sizeof(struct timespec), R, .arg_name = "uts"},
         {3, sizeof(size_t), SYSARG_INLINED, DRSYS_TYPE_UNSIGNED_INT, .arg_name = "sigsetsize"},
     }
    },
    {{PACKNUM(129,178,178,SYS_rt_sigqueueinfo),0},"rt_sigqueueinfo", OK, RLONG, 3,
     {
         {0, sizeof(pid_t), SYSARG_INLINED, DRSYS_TYPE_SIGNED_INT, .arg_name = "pid"},
         {1, sizeof(int), SYSARG_INLINED, DRSYS_TYPE_SIGNED_INT, .arg_name = "sig"},
         {2, sizeof(siginfo_t), R, .arg_name = "uinfo"},
     }
    },
    {{PACKNUM(130,179,179,SYS_rt_sigsuspend),0},"rt_sigsuspend", OK, RLONG, 2,
     {
         /* XXX 0, sizeof(siginfo_t), R, 0,
          * ****** special-case:  arg2, sizeof(struct vki_msqid64_ds), R,
          */
         {0, sizeof(void *), SYSARG_INLINED, DRSYS_TYPE_POINTER, .arg_name = "unewset"},
         {1, sizeof(size_t), SYSARG_INLINED, DRSYS_TYPE_UNSIGNED_INT, .arg_name = "sigsetsize"},
     }
    },
    /* Syscalls with 64-bit args (see the truncate64 comment): i386 uses the
     * kernel's sys_ia32_* wrappers, which split each 64-bit arg into two params.
     * ARM EABI passes each one in an even register pair, which we read as one
     * 8-byte param unless that would take us past r6; then we split it too.
     */
#if defined(X64)
    {{PACKNUM(17,180,180,SYS_pread64),0},"pread64", OK, RLONG, 4,
     {
         {0, sizeof(unsigned int), SYSARG_INLINED, DRSYS_TYPE_UNSIGNED_INT, .arg_name = "fd"},
         {1, -2, W, .arg_name = "buf"},
         {1, RET, W},
         {2, sizeof(size_t), SYSARG_INLINED, DRSYS_TYPE_UNSIGNED_INT, .arg_name = "count"},
         {3, sizeof(loff_t), SYSARG_INLINED, DRSYS_TYPE_SIGNED_INT, .arg_name = "pos"},
     }
    },
#elif defined(ARM)
    {{PACKNUM(17,180,180,SYS_pread64),0},"pread64", OK, RLONG, 5,
     {
         {0, sizeof(unsigned int), SYSARG_INLINED, DRSYS_TYPE_UNSIGNED_INT, .arg_name = "fd"},
         {1, -2, W, .arg_name = "buf"},
         {1, RET, W},
         {2, sizeof(size_t), SYSARG_INLINED, DRSYS_TYPE_UNSIGNED_INT, .arg_name = "count"},
         {3, sizeof(reg_t), SYSARG_INLINED, DRSYS_TYPE_UNSIGNED_INT, .arg_name = "unused"},
         {4, sizeof(loff_t), SYSARG_INLINED, DRSYS_TYPE_SIGNED_INT, .arg_name = "pos"},
     }
    },
#else
    {{PACKNUM(17,180,180,SYS_pread64),0},"pread64", OK, RLONG, 5,
     {
         {0, sizeof(unsigned int), SYSARG_INLINED, DRSYS_TYPE_UNSIGNED_INT, .arg_name = "fd"},
         {1, -2, W, .arg_name = "ubuf"},
         {1, RET, W},
         {2, sizeof(unsigned int), SYSARG_INLINED, DRSYS_TYPE_UNSIGNED_INT, .arg_name = "count"},
         {3, sizeof(unsigned int), SYSARG_INLINED, DRSYS_TYPE_UNSIGNED_INT, .arg_name = "poslo"},
         {4, sizeof(unsigned int), SYSARG_INLINED, DRSYS_TYPE_UNSIGNED_INT, .arg_name = "poshi"},
     }
    },
#endif
#if defined(X64)
    {{PACKNUM(18,181,181,SYS_pwrite64),0},"pwrite64", OK, RLONG, 4,
     {
         {0, sizeof(unsigned int), SYSARG_INLINED, DRSYS_TYPE_UNSIGNED_INT, .arg_name = "fd"},
         {1, -2, R, .arg_name = "buf"},
         {2, sizeof(size_t), SYSARG_INLINED, DRSYS_TYPE_UNSIGNED_INT, .arg_name = "count"},
         {3, sizeof(loff_t), SYSARG_INLINED, DRSYS_TYPE_SIGNED_INT, .arg_name = "pos"},
     }
    },
#elif defined(ARM)
    {{PACKNUM(18,181,181,SYS_pwrite64),0},"pwrite64", OK, RLONG, 5,
     {
         {0, sizeof(unsigned int), SYSARG_INLINED, DRSYS_TYPE_UNSIGNED_INT, .arg_name = "fd"},
         {1, -2, R, .arg_name = "buf"},
         {2, sizeof(size_t), SYSARG_INLINED, DRSYS_TYPE_UNSIGNED_INT, .arg_name = "count"},
         {3, sizeof(reg_t), SYSARG_INLINED, DRSYS_TYPE_UNSIGNED_INT, .arg_name = "unused"},
         {4, sizeof(loff_t), SYSARG_INLINED, DRSYS_TYPE_SIGNED_INT, .arg_name = "pos"},
     }
    },
#else
    {{PACKNUM(18,181,181,SYS_pwrite64),0},"pwrite64", OK, RLONG, 5,
     {
         {0, sizeof(unsigned int), SYSARG_INLINED, DRSYS_TYPE_UNSIGNED_INT, .arg_name = "fd"},
         {1, -2, R, .arg_name = "ubuf"},
         {2, sizeof(unsigned int), SYSARG_INLINED, DRSYS_TYPE_UNSIGNED_INT, .arg_name = "count"},
         {3, sizeof(unsigned int), SYSARG_INLINED, DRSYS_TYPE_UNSIGNED_INT, .arg_name = "poslo"},
         {4, sizeof(unsigned int), SYSARG_INLINED, DRSYS_TYPE_UNSIGNED_INT, .arg_name = "poshi"},
     }
    },
#endif
    {{PACKNUM(-1,182,182,-1),0},"chown16", OK, RLONG, 3,
     {
         {0,0, R|CT, CSTRING, .arg_name = "filename"},
         {1, sizeof(__kernel_old_uid_t), SYSARG_INLINED, DRSYS_TYPE_UNSIGNED_INT, .arg_name = "user"},
         {2, sizeof(__kernel_old_gid_t), SYSARG_INLINED, DRSYS_TYPE_UNSIGNED_INT, .arg_name = "group"},
     }
    },
    {{PACKNUM(79,183,183,SYS_getcwd),0},"getcwd", OK, RLONG, 2,
     {
         {0, -1, W, .arg_name = "buf"},
         {0, RET, W},
         {1, sizeof(unsigned long), SYSARG_INLINED, DRSYS_TYPE_UNSIGNED_INT, .arg_name = "size"},
     }
    },
    {{PACKNUM(125,184,184,SYS_capget),0},"capget", OK, RLONG, 2,
     {
         {0, sizeof(cap_user_header_t), R, .arg_name = "header"},
         {1, sizeof(cap_user_data_t), W, .arg_name = "dataptr"},
     }
    },
    {{PACKNUM(126,185,185,SYS_capset),0},"capset", OK, RLONG, 2,
     {
         {0, sizeof(cap_user_header_t), R, .arg_name = "header"},
         {1, sizeof(cap_user_data_t), R, .arg_name = "data"},
     }
    },
    {{PACKNUM(131,186,186,SYS_sigaltstack),0},"sigaltstack", OK, RLONG, 2,
     {
         /* XXX 0,****** special-case:  "sigaltstack(ss)", OK, RLONG, (Addr)&ss->ss_sp,
          * sizeof(ss->ss_sp), R, 0,  ****** special-case:  "sigaltstack(ss)", OK, RLONG,
          * (Addr)&ss->ss_size, sizeof(ss->ss_size), R, {1, sizeof(cap_user_data_t data), W},
          */
         {0, sizeof(void *), SYSARG_INLINED, DRSYS_TYPE_POINTER, .arg_name = "uss"},
         {1, sizeof(void *), SYSARG_INLINED, DRSYS_TYPE_POINTER, .arg_name = "uoss"},
     }
    },
    {{PACKNUM(40,187,187,SYS_sendfile),0},"sendfile", OK, RLONG, 4,
     {
         {0, sizeof(int), SYSARG_INLINED, DRSYS_TYPE_SIGNED_INT, .arg_name = "out_fd"},
         {1, sizeof(int), SYSARG_INLINED, DRSYS_TYPE_SIGNED_INT, .arg_name = "in_fd"},
         {2, sizeof(off_t), W, .arg_name = "offset"},
         {3, sizeof(size_t), SYSARG_INLINED, DRSYS_TYPE_UNSIGNED_INT, .arg_name = "count"},
     }
    },
    {{PACKNUM(-1,188,188,-1),0},"ni_syscall", OK, RLONG, 0,},
    {{PACKNUM(-1,189,189,-1),0},"ni_syscall", OK, RLONG, 0,},
    {{PACKNUM(58,190,190,-1),0},"vfork", OK, RLONG, 0,},
    {{PACKNUM(97,191,191,SYS_getrlimit),0},"getrlimit", OK, RLONG, 2,
     {
         {0, sizeof(unsigned int), SYSARG_INLINED, DRSYS_TYPE_UNSIGNED_INT, .arg_name = "resource"},
         {1, sizeof(struct rlimit), W, .arg_name = "rlim"},
     }
    },
    {{PACKNUM(-1,192,192,-1),0},"mmap2", OK, RLONG, 6,
     {
         {0, sizeof(void *), SYSARG_INLINED, DRSYS_TYPE_POINTER, .arg_name = "addr"},
         {1, sizeof(unsigned long), SYSARG_INLINED, DRSYS_TYPE_UNSIGNED_INT, .arg_name = "len"},
         {2, sizeof(unsigned long), SYSARG_INLINED, DRSYS_TYPE_UNSIGNED_INT, .arg_name = "prot"},
         {3, sizeof(unsigned long), SYSARG_INLINED, DRSYS_TYPE_UNSIGNED_INT, .arg_name = "flags"},
         {4, sizeof(unsigned long), SYSARG_INLINED, DRSYS_TYPE_UNSIGNED_INT, .arg_name = "fd"},
         {5, sizeof(unsigned long), SYSARG_INLINED, DRSYS_TYPE_UNSIGNED_INT, .arg_name = "pgoff"},
     }
    },
    {{PACKNUM(9,-1,-1,SYS_mmap),0},  "mmap",  OK, RLONG, 6,
     {
         {0, sizeof(unsigned long), SYSARG_INLINED, DRSYS_TYPE_UNSIGNED_INT, .arg_name = "addr"},
         {1, sizeof(unsigned long), SYSARG_INLINED, DRSYS_TYPE_UNSIGNED_INT, .arg_name = "len"},
         {2, sizeof(unsigned long), SYSARG_INLINED, DRSYS_TYPE_UNSIGNED_INT, .arg_name = "prot"},
         {3, sizeof(unsigned long), SYSARG_INLINED, DRSYS_TYPE_UNSIGNED_INT, .arg_name = "flags"},
         {4, sizeof(unsigned long), SYSARG_INLINED, DRSYS_TYPE_UNSIGNED_INT, .arg_name = "fd"},
         {5, sizeof(unsigned long), SYSARG_INLINED, DRSYS_TYPE_UNSIGNED_INT, .arg_name = "off"},
     }
    },
    /* The 64-bit length is split across two registers.  ARM EABI passes it in
     * an even register pair (r2:r3) after an unused r1, so we read the pair as
     * one 8-byte inlined param.  i386 passes it as two plain params
     * (sys_ia32_[f]truncate64): an 8-byte inlined param there would make us
     * read a 7th syscall param register, which i386 does not have.
     */
    {{PACKNUM(-1,193,193,-1),0},"truncate64", OK, RLONG, 3,
     {
#ifdef ARM
         {0,0, R|CT, CSTRING, .arg_name = "path"},
         {1, sizeof(reg_t), SYSARG_INLINED, DRSYS_TYPE_UNSIGNED_INT, .arg_name = "unused"},
         {2, sizeof(loff_t), SYSARG_INLINED, DRSYS_TYPE_SIGNED_INT, .arg_name = "length"},
#else
         {0,0, R|CT, CSTRING, .arg_name = "filename"},
         {1, sizeof(unsigned long), SYSARG_INLINED, DRSYS_TYPE_UNSIGNED_INT, .arg_name = "offset_low"},
         {2, sizeof(unsigned long), SYSARG_INLINED, DRSYS_TYPE_UNSIGNED_INT, .arg_name = "offset_high"},
#endif
     }
    },
    {{PACKNUM(-1,194,194,-1),0},"ftruncate64", OK, RLONG, 3,
     {
         {0, sizeof(unsigned int), SYSARG_INLINED, DRSYS_TYPE_UNSIGNED_INT, .arg_name = "fd"},
#ifdef ARM
         {1, sizeof(reg_t), SYSARG_INLINED, DRSYS_TYPE_UNSIGNED_INT, .arg_name = "unused"},
         {2, sizeof(loff_t), SYSARG_INLINED, DRSYS_TYPE_SIGNED_INT, .arg_name = "length"},
#else
         {1, sizeof(unsigned long), SYSARG_INLINED, DRSYS_TYPE_UNSIGNED_INT, .arg_name = "offset_low"},
         {2, sizeof(unsigned long), SYSARG_INLINED, DRSYS_TYPE_UNSIGNED_INT, .arg_name = "offset_high"},
#endif
     }
    },
#ifndef X64
    /* XXX i#1013: we'll need our own defs of stat64 for mixed-mode */
    {{PACKNUM(-1,195,195,SYS_stat64),0},"stat64", OK, RLONG, 2,
     {
         {0,0, R|CT, CSTRING, .arg_name = "filename"},
         {1, sizeof(struct stat64), W, .arg_name = "statbuf"},
     }
    },
    {{PACKNUM(-1,196,196,SYS_lstat64),0},"lstat64", OK, RLONG, 2,
     {
         {0,0, R|CT, CSTRING, .arg_name = "filename"},
         {1, sizeof(struct stat64), W, .arg_name = "statbuf"},
     }
    },
    {{PACKNUM(-1,197,197,SYS_fstat64),0},"fstat64", OK, RLONG, 2,
     {
         {0, sizeof(unsigned long), SYSARG_INLINED, DRSYS_TYPE_UNSIGNED_INT, .arg_name = "fd"},
         {1, sizeof(struct stat64), W, .arg_name = "statbuf"},
     }
    },
#endif
    {{PACKNUM(94,198,198,-1),0},"lchown", OK, RLONG, 3,
     {
         {0,0, R|CT, CSTRING, .arg_name = "filename"},
         {1, sizeof(uid_t), SYSARG_INLINED, DRSYS_TYPE_UNSIGNED_INT, .arg_name = "user"},
         {2, sizeof(gid_t), SYSARG_INLINED, DRSYS_TYPE_UNSIGNED_INT, .arg_name = "group"},
     }
    },
    {{PACKNUM(102,199,199,SYS_getuid),0},"getuid", OK, RLONG, 0,},
    {{PACKNUM(104,200,200,SYS_getgid),0},"getgid", OK, RLONG, 0,},
    {{PACKNUM(107,201,201,SYS_geteuid),0},"geteuid", OK, RLONG, 0,},
    {{PACKNUM(108,202,202,SYS_getegid),0},"getegid", OK, RLONG, 0,},
    {{PACKNUM(113,203,203,SYS_setreuid),0},"setreuid", OK, RLONG, 2,
     {
         {0, sizeof(uid_t), SYSARG_INLINED, DRSYS_TYPE_UNSIGNED_INT, .arg_name = "ruid"},
         {1, sizeof(uid_t), SYSARG_INLINED, DRSYS_TYPE_UNSIGNED_INT, .arg_name = "euid"},
     }
    },
    {{PACKNUM(114,204,204,SYS_setregid),0},"setregid", OK, RLONG, 2,
     {
         {0, sizeof(gid_t), SYSARG_INLINED, DRSYS_TYPE_UNSIGNED_INT, .arg_name = "rgid"},
         {1, sizeof(gid_t), SYSARG_INLINED, DRSYS_TYPE_UNSIGNED_INT, .arg_name = "egid"},
     }
    },
    {{PACKNUM(115,205,205,SYS_getgroups),0},"getgroups", OK, RLONG, 2,
     {
         /*XXX{{1, ARG1 * sizeof(vki_gid_t), W}, {1, RES * sizeof(vki_gid_t), W},}*/
         {0, sizeof(int), SYSARG_INLINED, DRSYS_TYPE_SIGNED_INT, .arg_name = "gidsetsize"},
         {1, sizeof(void *), SYSARG_INLINED, DRSYS_TYPE_POINTER, .arg_name = "grouplist"},
     }
    },
    {{PACKNUM(116,206,206,SYS_setgroups),0},"setgroups", OK, RLONG, 2,
     {
         /*XXX{{1, ARG1 * sizeof(vki_gid_t), R},}*/
         {0, sizeof(int), SYSARG_INLINED, DRSYS_TYPE_SIGNED_INT, .arg_name = "gidsetsize"},
         {1, sizeof(void *), SYSARG_INLINED, DRSYS_TYPE_POINTER, .arg_name = "grouplist"},
     }
    },
    {{PACKNUM(93,207,207,SYS_fchown),0},"fchown", OK, RLONG, 3,
     {
         {0, sizeof(unsigned int), SYSARG_INLINED, DRSYS_TYPE_UNSIGNED_INT, .arg_name = "fd"},
         {1, sizeof(uid_t), SYSARG_INLINED, DRSYS_TYPE_UNSIGNED_INT, .arg_name = "user"},
         {2, sizeof(gid_t), SYSARG_INLINED, DRSYS_TYPE_UNSIGNED_INT, .arg_name = "group"},
     }
    },
    {{PACKNUM(117,208,208,SYS_setresuid),0},"setresuid", OK, RLONG, 3,
     {
         {0, sizeof(uid_t), SYSARG_INLINED, DRSYS_TYPE_UNSIGNED_INT, .arg_name = "ruid"},
         {1, sizeof(uid_t), SYSARG_INLINED, DRSYS_TYPE_UNSIGNED_INT, .arg_name = "euid"},
         {2, sizeof(uid_t), SYSARG_INLINED, DRSYS_TYPE_UNSIGNED_INT, .arg_name = "suid"},
     }
    },
    {{PACKNUM(118,209,209,SYS_getresuid),0},"getresuid", OK, RLONG, 3,
     {
         {0, sizeof(uid_t), W, .arg_name = "ruidp"},
         {1, sizeof(uid_t), W, .arg_name = "euidp"},
         {2, sizeof(uid_t), W, .arg_name = "suidp"},
     }
    },
    {{PACKNUM(119,210,210,SYS_setresgid),0},"setresgid", OK, RLONG, 3,
     {
         {0, sizeof(gid_t), SYSARG_INLINED, DRSYS_TYPE_UNSIGNED_INT, .arg_name = "rgid"},
         {1, sizeof(gid_t), SYSARG_INLINED, DRSYS_TYPE_UNSIGNED_INT, .arg_name = "egid"},
         {2, sizeof(gid_t), SYSARG_INLINED, DRSYS_TYPE_UNSIGNED_INT, .arg_name = "sgid"},
     }
    },
    {{PACKNUM(120,211,211,SYS_getresgid),0},"getresgid", OK, RLONG, 3,
     {
         {0, sizeof(gid_t), W, .arg_name = "rgidp"},
         {1, sizeof(gid_t), W, .arg_name = "egidp"},
         {2, sizeof(gid_t), W, .arg_name = "sgidp"},
     }
    },
    {{PACKNUM(92,212,212,-1),0},"chown", OK, RLONG, 3,
     {
         {0,0, R|CT, CSTRING, .arg_name = "filename"},
         {1, sizeof(uid_t), SYSARG_INLINED, DRSYS_TYPE_UNSIGNED_INT, .arg_name = "user"},
         {2, sizeof(gid_t), SYSARG_INLINED, DRSYS_TYPE_UNSIGNED_INT, .arg_name = "group"},
     }
    },
    {{PACKNUM(105,213,213,SYS_setuid),0},"setuid", OK, RLONG, 1,
     {
         {0, sizeof(uid_t), SYSARG_INLINED, DRSYS_TYPE_UNSIGNED_INT, .arg_name = "uid"},
     }
    },
    {{PACKNUM(106,214,214,SYS_setgid),0},"setgid", OK, RLONG, 1,
     {
         {0, sizeof(gid_t), SYSARG_INLINED, DRSYS_TYPE_UNSIGNED_INT, .arg_name = "gid"},
     }
    },
    {{PACKNUM(122,215,215,SYS_setfsuid),0},"setfsuid", OK, RLONG, 1,
     {
         {0, sizeof(uid_t), SYSARG_INLINED, DRSYS_TYPE_UNSIGNED_INT, .arg_name = "uid"},
     }
    },
    {{PACKNUM(123,216,216,SYS_setfsgid),0},"setfsgid", OK, RLONG, 1,
     {
         {0, sizeof(gid_t), SYSARG_INLINED, DRSYS_TYPE_UNSIGNED_INT, .arg_name = "gid"},
     }
    },

    /* Slight divergence in ARM vs x86 for these 4 */
    {{PACKNUM(155,217,218,SYS_pivot_root),0},"pivot_root", OK, RLONG, 2,
     {
         /* XXX 0, sizeof(char), U, 1, sizeof(char), U, */
         {0, sizeof(void *), SYSARG_INLINED, DRSYS_TYPE_POINTER, .arg_name = "new_root"},
         {1, sizeof(void *), SYSARG_INLINED, DRSYS_TYPE_POINTER, .arg_name = "put_old"},
     }
    },
    {{PACKNUM(27,218,219,SYS_mincore),0},"mincore", OK, RLONG, 3,
     {
         {0, sizeof(unsigned long), SYSARG_INLINED, DRSYS_TYPE_UNSIGNED_INT, .arg_name = "start"},
         {1, sizeof(size_t), SYSARG_INLINED, DRSYS_TYPE_UNSIGNED_INT, .arg_name = "len"},
         {2,/*XXX: round up to next page size*/-1, W, .arg_name = "vec"},
     }
    },
    {{PACKNUM(28,219,220,SYS_madvise),0},"madvise", OK, RLONG, 3,
     {
         {0, sizeof(unsigned long), SYSARG_INLINED, DRSYS_TYPE_UNSIGNED_INT, .arg_name = "start"},
         {1, sizeof(size_t), SYSARG_INLINED, DRSYS_TYPE_UNSIGNED_INT, .arg_name = "len_in"},
         {2, sizeof(int), SYSARG_INLINED, DRSYS_TYPE_SIGNED_INT, .arg_name = "behavior"},
     }
    },
    {{PACKNUM(217,220,217,SYS_getdents64),0},"getdents64", OK, RLONG, 3,
     {
         {0, sizeof(unsigned int), SYSARG_INLINED, DRSYS_TYPE_UNSIGNED_INT, .arg_name = "fd"},
         {1, -2, W, .arg_name = "dirent"},
         {1, RET, W},
         {2, sizeof(unsigned int), SYSARG_INLINED, DRSYS_TYPE_UNSIGNED_INT, .arg_name = "count"},
     }
    },

    /*special-cased: 3rd arg not always required*/
    {{PACKNUM(-1,221,221,-1),0},"fcntl64", OK, RLONG, 2,
     {
         {0, sizeof(unsigned int), SYSARG_INLINED, DRSYS_TYPE_UNSIGNED_INT, .arg_name = "fd"},
         {1, sizeof(unsigned int), SYSARG_INLINED, DRSYS_TYPE_UNSIGNED_INT, .arg_name = "cmd"},
     }
    },
    {{PACKNUM(-1,222,222,-1),0},"ni_syscall", OK, RLONG, 0,},
    {{PACKNUM(-1,223,223,-1),0},"ni_syscall", OK, RLONG, 0,},
    {{PACKNUM(186,224,224,SYS_gettid),0},"gettid", OK, RLONG, 0,},
#if defined(X64)
    {{PACKNUM(187,225,225,SYS_readahead),0},"readahead", OK, RLONG, 3,
     {
         {0, sizeof(int), SYSARG_INLINED, DRSYS_TYPE_SIGNED_INT, .arg_name = "fd"},
         {1, sizeof(loff_t), SYSARG_INLINED, DRSYS_TYPE_SIGNED_INT, .arg_name = "offset"},
         {2, sizeof(size_t), SYSARG_INLINED, DRSYS_TYPE_UNSIGNED_INT, .arg_name = "count"},
     }
    },
#elif defined(ARM)
    {{PACKNUM(187,225,225,SYS_readahead),0},"readahead", OK, RLONG, 4,
     {
         {0, sizeof(int), SYSARG_INLINED, DRSYS_TYPE_SIGNED_INT, .arg_name = "fd"},
         {1, sizeof(reg_t), SYSARG_INLINED, DRSYS_TYPE_UNSIGNED_INT, .arg_name = "unused"},
         {2, sizeof(loff_t), SYSARG_INLINED, DRSYS_TYPE_SIGNED_INT, .arg_name = "offset"},
         {3, sizeof(size_t), SYSARG_INLINED, DRSYS_TYPE_UNSIGNED_INT, .arg_name = "count"},
     }
    },
#else
    {{PACKNUM(187,225,225,SYS_readahead),0},"readahead", OK, RLONG, 4,
     {
         {0, sizeof(int), SYSARG_INLINED, DRSYS_TYPE_SIGNED_INT, .arg_name = "fd"},
         {1, sizeof(unsigned int), SYSARG_INLINED, DRSYS_TYPE_UNSIGNED_INT, .arg_name = "off_lo"},
         {2, sizeof(unsigned int), SYSARG_INLINED, DRSYS_TYPE_UNSIGNED_INT, .arg_name = "off_hi"},
         {3, sizeof(size_t), SYSARG_INLINED, DRSYS_TYPE_UNSIGNED_INT, .arg_name = "count"},
     }
    },
#endif
    {{PACKNUM(188,226,226,SYS_setxattr),0},"setxattr", OK, RLONG, 5,
     {
         {0,0, R|CT, CSTRING, .arg_name = "pathname"},
         {1,0, R|CT, CSTRING, .arg_name = "name"},
         {2, -3, R, .arg_name = "value"},
         {3, sizeof(size_t), SYSARG_INLINED, DRSYS_TYPE_UNSIGNED_INT, .arg_name = "size"},
         {4, sizeof(int), SYSARG_INLINED, DRSYS_TYPE_SIGNED_INT, .arg_name = "flags"},
     }
    },
    {{PACKNUM(189,227,227,SYS_lsetxattr),0},"lsetxattr", OK, RLONG, 5,
     {
         {0,0, R|CT, CSTRING, .arg_name = "pathname"},
         {1,0, R|CT, CSTRING, .arg_name = "name"},
         {2, -3, R, .arg_name = "value"},
         {3, sizeof(size_t), SYSARG_INLINED, DRSYS_TYPE_UNSIGNED_INT, .arg_name = "size"},
         {4, sizeof(int), SYSARG_INLINED, DRSYS_TYPE_SIGNED_INT, .arg_name = "flags"},
     }
    },
    {{PACKNUM(190,228,228,SYS_fsetxattr),0},"fsetxattr", OK, RLONG, 5,
     {
         {0, sizeof(int), SYSARG_INLINED, DRSYS_TYPE_SIGNED_INT, .arg_name = "fd"},
         {1,0, R|CT, CSTRING, .arg_name = "name"},
         {2, -3, R, .arg_name = "value"},
         {3, sizeof(size_t), SYSARG_INLINED, DRSYS_TYPE_UNSIGNED_INT, .arg_name = "size"},
         {4, sizeof(int), SYSARG_INLINED, DRSYS_TYPE_SIGNED_INT, .arg_name = "flags"},
     }
    },
    {{PACKNUM(191,229,229,SYS_getxattr),0},"getxattr", OK, RLONG, 4,
     {
         {0,0, R|CT, CSTRING, .arg_name = "pathname"},
         {1,0, R|CT, CSTRING, .arg_name = "name"},
         {2, -3, W, .arg_name = "value"},
         {2, RET, W},
         {3, sizeof(size_t), SYSARG_INLINED, DRSYS_TYPE_UNSIGNED_INT, .arg_name = "size"},
     }
    },
    {{PACKNUM(192,230,230,SYS_lgetxattr),0},"lgetxattr", OK, RLONG, 4,
     {
         {0,0, R|CT, CSTRING, .arg_name = "pathname"},
         {1,0, R|CT, CSTRING, .arg_name = "name"},
         {2, -3, W, .arg_name = "value"},
         {2, RET, W},
         {3, sizeof(size_t), SYSARG_INLINED, DRSYS_TYPE_UNSIGNED_INT, .arg_name = "size"},
     }
    },
    {{PACKNUM(193,231,231,SYS_fgetxattr),0},"fgetxattr", OK, RLONG, 4,
     {
         {0, sizeof(int), SYSARG_INLINED, DRSYS_TYPE_SIGNED_INT, .arg_name = "fd"},
         {1,0, R|CT, CSTRING, .arg_name = "name"},
         {2, -3, W, .arg_name = "value"},
         {2, RET, W},
         {3, sizeof(size_t), SYSARG_INLINED, DRSYS_TYPE_UNSIGNED_INT, .arg_name = "size"},
     }
    },
    {{PACKNUM(194,232,232,SYS_listxattr),0},"listxattr", OK, RLONG, 3,
     {
         {0,0, R|CT, CSTRING, .arg_name = "pathname"},
         {1, -2, W, .arg_name = "list"},
         {1, RET, W},
         {2, sizeof(size_t), SYSARG_INLINED, DRSYS_TYPE_UNSIGNED_INT, .arg_name = "size"},
     }
    },
    {{PACKNUM(195,233,233,SYS_llistxattr),0},"llistxattr", OK, RLONG, 3,
     {
         {0,0, R|CT, CSTRING, .arg_name = "pathname"},
         {1, -2, W, .arg_name = "list"},
         {1, RET, W},
         {2, sizeof(size_t), SYSARG_INLINED, DRSYS_TYPE_UNSIGNED_INT, .arg_name = "size"},
     }
    },
    {{PACKNUM(196,234,234,SYS_flistxattr),0},"flistxattr", OK, RLONG, 3,
     {
         {0, sizeof(int), SYSARG_INLINED, DRSYS_TYPE_SIGNED_INT, .arg_name = "fd"},
         {1, -2, W, .arg_name = "list"},
         {1, RET, W},
         {2, sizeof(size_t), SYSARG_INLINED, DRSYS_TYPE_UNSIGNED_INT, .arg_name = "size"},
     }
    },
    {{PACKNUM(197,235,235,SYS_removexattr),0},"removexattr", OK, RLONG, 2,
     {
         {0,0, R|CT, CSTRING, .arg_name = "pathname"},
         {1,0, R|CT, CSTRING, .arg_name = "name"},
     }
    },
    {{PACKNUM(198,236,236,SYS_lremovexattr),0},"lremovexattr", OK, RLONG, 2,
     {
         {0,0, R|CT, CSTRING, .arg_name = "pathname"},
         {1,0, R|CT, CSTRING, .arg_name = "name"},
     }
    },
    {{PACKNUM(199,237,237,SYS_fremovexattr),0},"fremovexattr", OK, RLONG, 2,
     {
         {0, sizeof(int), SYSARG_INLINED, DRSYS_TYPE_SIGNED_INT, .arg_name = "fd"},
         {1,0, R|CT, CSTRING, .arg_name = "name"},
     }
    },
    {{PACKNUM(200,238,238,SYS_tkill),0},"tkill", OK, RLONG, 2,
     {
         {0, sizeof(pid_t), SYSARG_INLINED, DRSYS_TYPE_SIGNED_INT, .arg_name = "pid"},
         {1, sizeof(int), SYSARG_INLINED, DRSYS_TYPE_SIGNED_INT, .arg_name = "sig"},
     }
    },
    {{PACKNUM(-1,239,239,-1),0},"sendfile64", OK, RLONG, 4,
     {
         {0, sizeof(int), SYSARG_INLINED, DRSYS_TYPE_SIGNED_INT, .arg_name = "out_fd"},
         {1, sizeof(int), SYSARG_INLINED, DRSYS_TYPE_SIGNED_INT, .arg_name = "in_fd"},
         {2, sizeof(loff_t), W, .arg_name = "offset"},
         {3, sizeof(size_t), SYSARG_INLINED, DRSYS_TYPE_UNSIGNED_INT, .arg_name = "count"},
     }
    },
    {{PACKNUM(202,240,240,SYS_futex),0},"futex", OK, RLONG, 3,
     {
         {0, sizeof(uint), R, .arg_name = "uaddr"},
         {1, sizeof(int), SYSARG_INLINED, DRSYS_TYPE_SIGNED_INT, .arg_name = "op"},
         {2, sizeof(unsigned int), SYSARG_INLINED, DRSYS_TYPE_UNSIGNED_INT, .arg_name = "val"},
     }
    },/*rest are special-cased*/
    {{PACKNUM(203,241,241,SYS_sched_setaffinity),0},"sched_setaffinity", OK, RLONG, 3,
     {
         {0, sizeof(pid_t), SYSARG_INLINED, DRSYS_TYPE_SIGNED_INT, .arg_name = "pid"},
         {1, sizeof(unsigned int), SYSARG_INLINED, DRSYS_TYPE_UNSIGNED_INT, .arg_name = "len"},
         {2, -1, R, .arg_name = "user_mask_ptr"},
     }
    },
    {{PACKNUM(204,242,242,SYS_sched_getaffinity),0},"sched_getaffinity", OK, RLONG, 3,
     {
         {0, sizeof(pid_t), SYSARG_INLINED, DRSYS_TYPE_SIGNED_INT, .arg_name = "pid"},
         {1, sizeof(unsigned int), SYSARG_INLINED, DRSYS_TYPE_UNSIGNED_INT, .arg_name = "len"},
         {2, -1, W, .arg_name = "user_mask_ptr"},
     }
    },

    /* ARM numbers are off after skipping these 2 x86-only syscalls */
    {{PACKNUM(205,243,-1,-1),0},"set_thread_area", OK, RLONG,
      /* XXX: ***Missing prototype*** */ },
    {{PACKNUM(211,244,-1,-1),0},"get_thread_area", OK, RLONG,
      /* XXX: ***Missing prototype*** */ },
    {{PACKNUM(206,245,243,SYS_io_setup),0},"io_setup", OK, RLONG, 2,
     {
         /*XXX type: {{1, sizeof(aio_context_t), W},}*/
         {0, sizeof(unsigned int), SYSARG_INLINED, DRSYS_TYPE_UNSIGNED_INT, .arg_name = "nr_events"},
         {1, sizeof(void *), SYSARG_INLINED, DRSYS_TYPE_POINTER, .arg_name = "ctxp"},
     }
    },
    {{PACKNUM(207,246,244,SYS_io_destroy),0},"io_destroy", OK, RLONG, 1,
     {
         {0, sizeof(unsigned long), SYSARG_INLINED, DRSYS_TYPE_UNSIGNED_INT, .arg_name = "ctx"},
     }
    },
    {{PACKNUM(208,247,245,SYS_io_getevents),0},"io_getevents", OK, RLONG, 5,
     {
         /* XXX 3, sizeof(struct io_event), W, 3,****** special-case:  cb->aio_buf,
          * vev->result, W,{4, sizeof(struct timespec), R},
          */
         {0, sizeof(unsigned long), SYSARG_INLINED, DRSYS_TYPE_UNSIGNED_INT, .arg_name = "ctx_id"},
         {1, sizeof(long), SYSARG_INLINED, DRSYS_TYPE_SIGNED_INT, .arg_name = "min_nr"},
         {2, sizeof(long), SYSARG_INLINED, DRSYS_TYPE_SIGNED_INT, .arg_name = "nr"},
         {3, sizeof(void *), SYSARG_INLINED, DRSYS_TYPE_POINTER, .arg_name = "events"},
         {4, sizeof(void *), SYSARG_INLINED, DRSYS_TYPE_POINTER, .arg_name = "timeout"},
     }
    },
    {{PACKNUM(209,248,246,SYS_io_submit),0},"io_submit", OK, RLONG, 3,
     {
         /* XXX 2, ARG2*sizeof(struct vki_iocb *), R, 2,****** special-case:
          * "io_submit(PWRITE)", OK, RLONG, cb->aio_buf, cb->aio_nbytes, R,
          */
         {0, sizeof(unsigned long), SYSARG_INLINED, DRSYS_TYPE_UNSIGNED_INT, .arg_name = "ctx_id"},
         {1, sizeof(long), SYSARG_INLINED, DRSYS_TYPE_SIGNED_INT, .arg_name = "nr"},
         {2, sizeof(void *), SYSARG_INLINED, DRSYS_TYPE_POINTER, .arg_name = "iocbpp"},
     }
    },
    {{PACKNUM(210,249,247,SYS_io_cancel),0},"io_cancel", OK, RLONG, 3,
     {
         /* XXX type: {{1, sizeof(struct iocb), R},{2, sizeof(struct io_event), W},}
          */
         {0, sizeof(unsigned long), SYSARG_INLINED, DRSYS_TYPE_UNSIGNED_INT, .arg_name = "ctx_id"},
         {1, sizeof(void *), SYSARG_INLINED, DRSYS_TYPE_POINTER, .arg_name = "iocb"},
         {2, sizeof(void *), SYSARG_INLINED, DRSYS_TYPE_POINTER, .arg_name = "result"},
     }
    },
#if defined(X64)
    {{PACKNUM(221,250,-1,SYS_fadvise64),0},"fadvise64", OK, RLONG, 4,
     {
         {0, sizeof(int), SYSARG_INLINED, DRSYS_TYPE_SIGNED_INT, .arg_name = "fd"},
         {1, sizeof(loff_t), SYSARG_INLINED, DRSYS_TYPE_SIGNED_INT, .arg_name = "offset"},
         {2, sizeof(size_t), SYSARG_INLINED, DRSYS_TYPE_UNSIGNED_INT, .arg_name = "len"},
         {3, sizeof(int), SYSARG_INLINED, DRSYS_TYPE_SIGNED_INT, .arg_name = "advice"},
     }
    },
#else
    {{PACKNUM(221,250,-1,SYS_fadvise64),0},"fadvise64", OK, RLONG, 5,
     {
         {0, sizeof(int), SYSARG_INLINED, DRSYS_TYPE_SIGNED_INT, .arg_name = "fd"},
         {1, sizeof(unsigned int), SYSARG_INLINED, DRSYS_TYPE_UNSIGNED_INT, .arg_name = "offset_lo"},
         {2, sizeof(unsigned int), SYSARG_INLINED, DRSYS_TYPE_UNSIGNED_INT, .arg_name = "offset_hi"},
         {3, sizeof(size_t), SYSARG_INLINED, DRSYS_TYPE_UNSIGNED_INT, .arg_name = "len"},
         {4, sizeof(int), SYSARG_INLINED, DRSYS_TYPE_SIGNED_INT, .arg_name = "advice"},
     }
    },
#endif
    {{PACKNUM(-1,251,-1,-1),0},"ni_syscall", OK, RLONG, 0,},
    {{PACKNUM(231,252,248,SYS_exit_group),0},"exit_group", OK, RLONG, 1,
     {
         {0, sizeof(int), SYSARG_INLINED, DRSYS_TYPE_SIGNED_INT, .arg_name = "error_code"},
     }
    },
#if defined(X64)
    {{PACKNUM(212,253,249,SYS_lookup_dcookie),0},"lookup_dcookie", OK, RLONG, 3,
     {
         /* Removed in Linux 6.10. */
         /* XXX 1, sizeof(char), U,{2, -3, W},{2, RET, W}, */
         {0, sizeof(uint64), SYSARG_INLINED, DRSYS_TYPE_UNSIGNED_INT, .arg_name = "cookie64"},
         {1, sizeof(void *), SYSARG_INLINED, DRSYS_TYPE_POINTER, .arg_name = "buf"},
         {2, sizeof(size_t), SYSARG_INLINED, DRSYS_TYPE_UNSIGNED_INT, .arg_name = "len"},
     }
    },
#elif defined(ARM)
    {{PACKNUM(212,253,249,SYS_lookup_dcookie),0},"lookup_dcookie", OK, RLONG, 3,
     {
         /* Removed in Linux 6.10. */
         /* XXX 1, sizeof(char), U,{2, -3, W},{2, RET, W}, */
         {0, sizeof(uint64), SYSARG_INLINED, DRSYS_TYPE_UNSIGNED_INT, .arg_name = "cookie64"},
         {1, sizeof(void *), SYSARG_INLINED, DRSYS_TYPE_POINTER, .arg_name = "buf"},
         {2, sizeof(size_t), SYSARG_INLINED, DRSYS_TYPE_UNSIGNED_INT, .arg_name = "len"},
     }
    },
#else
    {{PACKNUM(212,253,249,SYS_lookup_dcookie),0},"lookup_dcookie", OK, RLONG, 4,
     {
         /* Removed in Linux 6.10. */
         /* XXX 1, sizeof(char), U,{2, -3, W},{2, RET, W}, */
         {0, sizeof(unsigned int), SYSARG_INLINED, DRSYS_TYPE_UNSIGNED_INT, .arg_name = "w0"},
         {1, sizeof(unsigned int), SYSARG_INLINED, DRSYS_TYPE_UNSIGNED_INT, .arg_name = "w1"},
         {2, sizeof(void *), SYSARG_INLINED, DRSYS_TYPE_POINTER, .arg_name = "buf"},
         {3, sizeof(size_t), SYSARG_INLINED, DRSYS_TYPE_UNSIGNED_INT, .arg_name = "len"},
     }
    },
#endif
    {{PACKNUM(213,254,250,-1),0},"epoll_create", OK, RLONG, 1,
     {
         {0, sizeof(int), SYSARG_INLINED, DRSYS_TYPE_SIGNED_INT, .arg_name = "size"},
     }
    },
    {{PACKNUM(233,255,251,SYS_epoll_ctl),0},"epoll_ctl", OK, RLONG, 4,
     {
         {0, sizeof(int), SYSARG_INLINED, DRSYS_TYPE_SIGNED_INT, .arg_name = "epfd"},
         {1, sizeof(int), SYSARG_INLINED, DRSYS_TYPE_SIGNED_INT, .arg_name = "op"},
         {2, sizeof(int), SYSARG_INLINED, DRSYS_TYPE_SIGNED_INT, .arg_name = "fd"},
         {3, sizeof(struct epoll_event), R, .arg_name = "event"},
     }
    },
    {{PACKNUM(232,256,252,-1),0},"epoll_wait", OK, RLONG, 4,
     {
         {0, sizeof(int), SYSARG_INLINED, DRSYS_TYPE_SIGNED_INT, .arg_name = "epfd"},
         {1, -2, W|SYSARG_SIZE_IN_ELEMENTS, sizeof(struct epoll_event), .arg_name = "events"},
         {1, RET, W|SYSARG_SIZE_IN_ELEMENTS, sizeof(struct epoll_event)},
         {2, sizeof(int), SYSARG_INLINED, DRSYS_TYPE_SIGNED_INT, .arg_name = "maxevents"},
         {3, sizeof(int), SYSARG_INLINED, DRSYS_TYPE_SIGNED_INT, .arg_name = "timeout"},
     }
    },
    {{PACKNUM(216,257,253,SYS_remap_file_pages),0},"remap_file_pages", OK, RLONG, 5,
     {
         {0, sizeof(unsigned long), SYSARG_INLINED, DRSYS_TYPE_UNSIGNED_INT, .arg_name = "start"},
         {1, sizeof(unsigned long), SYSARG_INLINED, DRSYS_TYPE_UNSIGNED_INT, .arg_name = "size"},
         {2, sizeof(unsigned long), SYSARG_INLINED, DRSYS_TYPE_UNSIGNED_INT, .arg_name = "prot"},
         {3, sizeof(unsigned long), SYSARG_INLINED, DRSYS_TYPE_UNSIGNED_INT, .arg_name = "pgoff"},
         {4, sizeof(unsigned long), SYSARG_INLINED, DRSYS_TYPE_UNSIGNED_INT, .arg_name = "flags"},
     }
    },
    {{PACKNUM(218,258,256,SYS_set_tid_address),0},"set_tid_address", OK, RLONG, 1,
     {
         /* XXX 0, sizeof(int), U, */
         {0, sizeof(void *), SYSARG_INLINED, DRSYS_TYPE_POINTER, .arg_name = "tidptr"},
     }
    },
    {{PACKNUM(222,259,257,SYS_timer_create),0},"timer_create", OK, RLONG, 3,
     {
         {0, sizeof(clockid_t), SYSARG_INLINED, DRSYS_TYPE_SIGNED_INT, .arg_name = "which_clock"},
         {1, sizeof(struct sigevent), R, .arg_name = "timer_event_spec"},
         {2, sizeof(timer_t), W, .arg_name = "created_timer_id"},
     }
    },
    {{PACKNUM(223,260,258,SYS_timer_settime),0},"timer_settime", OK, RLONG, 4,
     {
         {0, sizeof(int), SYSARG_INLINED, DRSYS_TYPE_SIGNED_INT, .arg_name = "timer_id"},
         {1, sizeof(int), SYSARG_INLINED, DRSYS_TYPE_SIGNED_INT, .arg_name = "flags"},
         {2, sizeof(struct itimerspec), R, .arg_name = "new_setting"},
         {3, sizeof(struct itimerspec), W, .arg_name = "old_setting"},
     }
    },
    {{PACKNUM(224,261,259,SYS_timer_gettime),0},"timer_gettime", OK, RLONG, 2,
     {
         {0, sizeof(int), SYSARG_INLINED, DRSYS_TYPE_SIGNED_INT, .arg_name = "timer_id"},
         {1, sizeof(struct itimerspec), W, .arg_name = "setting"},
     }
    },
    {{PACKNUM(225,262,260,SYS_timer_getoverrun),0},"timer_getoverrun", OK, RLONG, 1,
     {
         {0, sizeof(int), SYSARG_INLINED, DRSYS_TYPE_SIGNED_INT, .arg_name = "timer_id"},
     }
    },
    {{PACKNUM(226,263,261,SYS_timer_delete),0},"timer_delete", OK, RLONG, 1,
     {
         {0, sizeof(int), SYSARG_INLINED, DRSYS_TYPE_SIGNED_INT, .arg_name = "timer_id"},
     }
    },
    {{PACKNUM(227,264,262,SYS_clock_settime),0},"clock_settime", OK, RLONG, 2,
     {
         {0, sizeof(clockid_t), SYSARG_INLINED, DRSYS_TYPE_SIGNED_INT, .arg_name = "which_clock"},
         {1, sizeof(struct timespec), R, .arg_name = "tp"},
     }
    },
    {{PACKNUM(228,265,263,SYS_clock_gettime),0},"clock_gettime", OK, RLONG, 2,
     {
         {0, sizeof(clockid_t), SYSARG_INLINED, DRSYS_TYPE_SIGNED_INT, .arg_name = "which_clock"},
         {1, sizeof(struct timespec), W, .arg_name = "tp"},
     }
    },
    {{PACKNUM(229,266,264,SYS_clock_getres),0},"clock_getres", OK, RLONG, 2,
     {
         {0, sizeof(clockid_t), SYSARG_INLINED, DRSYS_TYPE_SIGNED_INT, .arg_name = "which_clock"},
         {1, sizeof(struct timespec), W, .arg_name = "tp"},
     }
    },
    {{PACKNUM(230,267,265,SYS_clock_nanosleep),0},"clock_nanosleep", OK, RLONG, 4,
     {
         {0, sizeof(clockid_t), SYSARG_INLINED, DRSYS_TYPE_SIGNED_INT, .arg_name = "which_clock"},
         {1, sizeof(int), SYSARG_INLINED, DRSYS_TYPE_SIGNED_INT, .arg_name = "flags"},
         {2, sizeof(struct timespec), R, .arg_name = "rqtp"},
         {3, sizeof(struct timespec), W, .arg_name = "rmtp"},
     }
    },
    {{PACKNUM(-1,268,266,-1),0},"statfs64", OK, RLONG, 3,
     {
         {0,0, R|CT, CSTRING, .arg_name = "pathname"},
         {1, sizeof(size_t), SYSARG_INLINED, DRSYS_TYPE_UNSIGNED_INT, .arg_name = "sz"},
         {2, -1, W, .arg_name = "buf"},
     }
    },
    {{PACKNUM(-1,269,267,-1),0},"fstatfs64", OK, RLONG, 3,
     {
         {0, sizeof(unsigned int), SYSARG_INLINED, DRSYS_TYPE_UNSIGNED_INT, .arg_name = "fd"},
         {1, sizeof(size_t), SYSARG_INLINED, DRSYS_TYPE_UNSIGNED_INT, .arg_name = "sz"},
         {2, -1, W, .arg_name = "buf"},
     }
    },
    {{PACKNUM(234,270,268,SYS_tgkill),0},"tgkill", OK, RLONG, 3,
     {
         {0, sizeof(pid_t), SYSARG_INLINED, DRSYS_TYPE_SIGNED_INT, .arg_name = "tgid"},
         {1, sizeof(pid_t), SYSARG_INLINED, DRSYS_TYPE_SIGNED_INT, .arg_name = "pid"},
         {2, sizeof(int), SYSARG_INLINED, DRSYS_TYPE_SIGNED_INT, .arg_name = "sig"},
     }
    },
    {{PACKNUM(235,271,269,-1),0},"utimes", OK, RLONG, 2,
     {
         {0,0, R|CT, CSTRING, .arg_name = "filename"},
         {1,2 * sizeof(struct timeval), R, .arg_name = "utimes"},
     }
    },
    /* Both 64-bit args are split into 32-bit halves.  ARM reorders the params
     * (arm_fadvise64_64) so that advice fills r1 and the halves need no padding.
     * We do not read the halves as 8-byte params: on ARM that would take us past
     * r6, the last syscall param register (see the truncate64 comment).
     */
    {{PACKNUM(-1,272,270,-1),0},"fadvise64_64", OK, RLONG, 6,
     {
         {0, sizeof(int), SYSARG_INLINED, DRSYS_TYPE_SIGNED_INT, .arg_name = "fd"},
#ifdef ARM
         {1, sizeof(int), SYSARG_INLINED, DRSYS_TYPE_SIGNED_INT, .arg_name = "advice"},
         {2, sizeof(unsigned int), SYSARG_INLINED, DRSYS_TYPE_UNSIGNED_INT, .arg_name = "offset_low"},
         {3, sizeof(unsigned int), SYSARG_INLINED, DRSYS_TYPE_UNSIGNED_INT, .arg_name = "offset_high"},
         {4, sizeof(unsigned int), SYSARG_INLINED, DRSYS_TYPE_UNSIGNED_INT, .arg_name = "len_low"},
         {5, sizeof(unsigned int), SYSARG_INLINED, DRSYS_TYPE_UNSIGNED_INT, .arg_name = "len_high"},
#else
         {1, sizeof(unsigned int), SYSARG_INLINED, DRSYS_TYPE_UNSIGNED_INT, .arg_name = "offset_low"},
         {2, sizeof(unsigned int), SYSARG_INLINED, DRSYS_TYPE_UNSIGNED_INT, .arg_name = "offset_high"},
         {3, sizeof(unsigned int), SYSARG_INLINED, DRSYS_TYPE_UNSIGNED_INT, .arg_name = "len_low"},
         {4, sizeof(unsigned int), SYSARG_INLINED, DRSYS_TYPE_UNSIGNED_INT, .arg_name = "len_high"},
         {5, sizeof(int), SYSARG_INLINED, DRSYS_TYPE_SIGNED_INT, .arg_name = "advice"},
#endif
     }
    },
    {{PACKNUM(-1,273,-1,-1),0},"ni_syscall", OK, RLONG, 0,},
    {{PACKNUM(237,274,319,SYS_mbind),0},"mbind", OK, RLONG, 6,
     {
         /*XXX {{3, VG_ROUNDUP(ARG5, sizeof(UWord))/sizeof(UWord), R,},}*/
         {0, sizeof(unsigned long), SYSARG_INLINED, DRSYS_TYPE_UNSIGNED_INT, .arg_name = "start"},
         {1, sizeof(unsigned long), SYSARG_INLINED, DRSYS_TYPE_UNSIGNED_INT, .arg_name = "len"},
         {2, sizeof(unsigned long), SYSARG_INLINED, DRSYS_TYPE_UNSIGNED_INT, .arg_name = "mode"},
         {3, sizeof(void *), SYSARG_INLINED, DRSYS_TYPE_POINTER, .arg_name = "nmask"},
         {4, sizeof(unsigned long), SYSARG_INLINED, DRSYS_TYPE_UNSIGNED_INT, .arg_name = "maxnode"},
         {5, sizeof(unsigned int), SYSARG_INLINED, DRSYS_TYPE_UNSIGNED_INT, .arg_name = "flags"},
     }
    },
    {{PACKNUM(239,275,320,SYS_get_mempolicy),0},"get_mempolicy", OK, RLONG, 5,
     {
         /*XXX {{0, sizeof(int), W}, {1, VG_ROUNDUP(ARG3,
          * sizeof(UWord)*8)/sizeof(UWord), W},}
          */
         {0, sizeof(void *), SYSARG_INLINED, DRSYS_TYPE_POINTER, .arg_name = "policy"},
         {1, sizeof(void *), SYSARG_INLINED, DRSYS_TYPE_POINTER, .arg_name = "nmask"},
         {2, sizeof(unsigned long), SYSARG_INLINED, DRSYS_TYPE_UNSIGNED_INT, .arg_name = "maxnode"},
         {3, sizeof(unsigned long), SYSARG_INLINED, DRSYS_TYPE_UNSIGNED_INT, .arg_name = "addr"},
         {4, sizeof(unsigned long), SYSARG_INLINED, DRSYS_TYPE_UNSIGNED_INT, .arg_name = "flags"},
     }
    },
    {{PACKNUM(238,276,321,SYS_set_mempolicy),0},"set_mempolicy", OK, RLONG, 3,
     {
         /*XXX {{1, VG_ROUNDUP(ARG3, sizeof(UWord))/sizeof(UWord), R},}*/
         {0, sizeof(int), SYSARG_INLINED, DRSYS_TYPE_SIGNED_INT, .arg_name = "mode"},
         {1, sizeof(void *), SYSARG_INLINED, DRSYS_TYPE_POINTER, .arg_name = "nmask"},
         {2, sizeof(unsigned long), SYSARG_INLINED, DRSYS_TYPE_UNSIGNED_INT, .arg_name = "maxnode"},
     }
    },
    {{PACKNUM(240,277,274,SYS_mq_open),0},"mq_open", OK, RLONG, 4,
     {
         /* XXX 0, CSTRING, R, 0,****** special-case:  "mq_open(attr->mq_msgsize)", OK,
          * RLONG, (Addr)&attr->mq_msgsize, sizeof(attr->mq_msgsize), R, 3,
          * sizeof(struct mq_attr), U,
          */
         {0, sizeof(void *), SYSARG_INLINED, DRSYS_TYPE_POINTER, .arg_name = "u_name"},
         {1, sizeof(int), SYSARG_INLINED, DRSYS_TYPE_SIGNED_INT, .arg_name = "oflag"},
         {2, sizeof(mode_t), SYSARG_INLINED, DRSYS_TYPE_UNSIGNED_INT, .arg_name = "mode"},
         {3, sizeof(void *), SYSARG_INLINED, DRSYS_TYPE_POINTER, .arg_name = "u_attr"},
     }
    },
    {{PACKNUM(241,278,275,SYS_mq_unlink),0},"mq_unlink", OK, RLONG, 1,
     {
         {0,0, R|CT, CSTRING, .arg_name = "u_name"},
     }
    },
    {{PACKNUM(242,279,276,SYS_mq_timedsend),0},"mq_timedsend", OK, RLONG, 5,
     {
         {0, sizeof(int), SYSARG_INLINED, DRSYS_TYPE_SIGNED_INT, .arg_name = "mqdes"},
         {1, -2, R, .arg_name = "u_msg_ptr"},
         {2, sizeof(size_t), SYSARG_INLINED, DRSYS_TYPE_UNSIGNED_INT, .arg_name = "msg_len"},
         {3, sizeof(unsigned int), SYSARG_INLINED, DRSYS_TYPE_UNSIGNED_INT, .arg_name = "msg_prio"},
         {4, sizeof(struct timespec), R, .arg_name = "u_abs_timeout"
     },
     }
    },
    {{PACKNUM(243,280,277,SYS_mq_timedreceive),0},"mq_timedreceive", OK, RLONG, 5,
     {
         {0, sizeof(int), SYSARG_INLINED, DRSYS_TYPE_SIGNED_INT, .arg_name = "mqdes"},
         {1, -2, W, .arg_name = "u_msg_ptr"},
         {2, sizeof(size_t), SYSARG_INLINED, DRSYS_TYPE_UNSIGNED_INT, .arg_name = "msg_len"},
         {3, sizeof(unsigned int), W, .arg_name = "u_msg_prio"},
         {4, sizeof(struct timespec), R, .arg_name = "u_abs_timeout"
     },
     }
    },
    {{PACKNUM(244,281,278,SYS_mq_notify),0},"mq_notify", OK, RLONG, 2,
     {
         {0, sizeof(int), SYSARG_INLINED, DRSYS_TYPE_SIGNED_INT, .arg_name = "mqdes"},
         {1, sizeof(struct sigevent), R, .arg_name = "u_notification"},
     }
    },
    {{PACKNUM(245,282,279,SYS_mq_getsetattr),0},"mq_getsetattr", OK, RLONG, 3,
     {
         /* XXX 1,****** special-case:  "mq_getsetattr(mqstat->mq_flags)", OK, RLONG,
          * (Addr)&attr->mq_flags, sizeof(attr->mq_flags), R,{2, sizeof(struct mq_attr), W},
          */
         {0, sizeof(int), SYSARG_INLINED, DRSYS_TYPE_SIGNED_INT, .arg_name = "mqdes"},
         {1, sizeof(void *), SYSARG_INLINED, DRSYS_TYPE_POINTER, .arg_name = "u_mqstat"},
         {2, sizeof(void *), SYSARG_INLINED, DRSYS_TYPE_POINTER, .arg_name = "u_omqstat"},
     }
    },
    {{PACKNUM(246,283,347,SYS_kexec_load),0},"kexec_load", OK, RLONG, 4,
     {
         /* XXX 2, sizeof(struct kexec_segment), U, */
         {0, sizeof(unsigned long), SYSARG_INLINED, DRSYS_TYPE_UNSIGNED_INT, .arg_name = "entry"},
         {1, sizeof(unsigned long), SYSARG_INLINED, DRSYS_TYPE_UNSIGNED_INT, .arg_name = "nr_segments"},
         {2, sizeof(void *), SYSARG_INLINED, DRSYS_TYPE_POINTER, .arg_name = "segments"},
         {3, sizeof(unsigned long), SYSARG_INLINED, DRSYS_TYPE_UNSIGNED_INT, .arg_name = "flags"},
     }
    },
    {{PACKNUM(247,284,280,SYS_waitid),0},"waitid", OK, RLONG, 5,
     {
         {0, sizeof(int), SYSARG_INLINED, DRSYS_TYPE_SIGNED_INT, .arg_name = "which"},
         {1, sizeof(pid_t), SYSARG_INLINED, DRSYS_TYPE_SIGNED_INT, .arg_name = "upid"},
         {2, sizeof(siginfo_t), W, .arg_name = "infop"},
         {3, sizeof(int), SYSARG_INLINED, DRSYS_TYPE_SIGNED_INT, .arg_name = "options"},
         {4, sizeof(struct rusage), W, .arg_name = "ru"},
     }
    },
    {{PACKNUM(-1,285,-1,-1),0},"ni_syscall", OK, RLONG, 0,},
    {{PACKNUM(248,286,309,SYS_add_key),0},"add_key", OK, RLONG, 5,
     {
         {0,0, R|CT, CSTRING, .arg_name = "_type"},
         {1,0, R|CT, CSTRING, .arg_name = "_description"},
         {2, -3, R, .arg_name = "_payload"},
         {3, sizeof(size_t), SYSARG_INLINED, DRSYS_TYPE_UNSIGNED_INT, .arg_name = "plen"},
         {4, sizeof(int), SYSARG_INLINED, DRSYS_TYPE_SIGNED_INT, .arg_name = "ringid"},
     }
    },
    {{PACKNUM(249,287,310,SYS_request_key),0},"request_key", OK, RLONG, 4,
     {
         {0,0, R|CT, CSTRING, .arg_name = "_type"},
         {1,0, R|CT, CSTRING, .arg_name = "_description"},
         {2,0, R|CT, CSTRING, .arg_name = "_callout_info"},
         {3, sizeof(int), SYSARG_INLINED, DRSYS_TYPE_SIGNED_INT, .arg_name = "destringid"},
     }
    },
    {{PACKNUM(250,288,311,SYS_keyctl),0},"keyctl", OK, RLONG, 5,
     {
         {0, sizeof(int), SYSARG_INLINED, DRSYS_TYPE_SIGNED_INT, .arg_name = "option"},
         {1,0, R|CT, CSTRING, .arg_name = "arg2"},
         {2, -3, R, .arg_name = "arg3"},
         {2, RET, R},
         {3,0, R|CT, CSTRING, .arg_name = "arg4"},
         {4, sizeof(unsigned long), SYSARG_INLINED, DRSYS_TYPE_UNSIGNED_INT, .arg_name = "arg5"},
     }
    },
    {{PACKNUM(251,289,314,SYS_ioprio_set),0},"ioprio_set", OK, RLONG, 3,
     {
         {0, sizeof(int), SYSARG_INLINED, DRSYS_TYPE_SIGNED_INT, .arg_name = "which"},
         {1, sizeof(int), SYSARG_INLINED, DRSYS_TYPE_SIGNED_INT, .arg_name = "who"},
         {2, sizeof(int), SYSARG_INLINED, DRSYS_TYPE_SIGNED_INT, .arg_name = "ioprio"},
     }
    },
    {{PACKNUM(252,290,315,SYS_ioprio_get),0},"ioprio_get", OK, RLONG, 2,
     {
         {0, sizeof(int), SYSARG_INLINED, DRSYS_TYPE_SIGNED_INT, .arg_name = "which"},
         {1, sizeof(int), SYSARG_INLINED, DRSYS_TYPE_SIGNED_INT, .arg_name = "who"},
     }
    },
    {{PACKNUM(253,291,316,-1),0},"inotify_init", OK, RLONG, 0,},
    {{PACKNUM(254,292,317,SYS_inotify_add_watch),0},"inotify_add_watch", OK, RLONG, 3,
     {
         {0, sizeof(int), SYSARG_INLINED, DRSYS_TYPE_SIGNED_INT, .arg_name = "fd"},
         {1,0, R|CT, CSTRING, .arg_name = "pathname"},
         {2, sizeof(unsigned int), SYSARG_INLINED, DRSYS_TYPE_UNSIGNED_INT, .arg_name = "mask"},
     }
    },
    {{PACKNUM(255,293,318,SYS_inotify_rm_watch),0},"inotify_rm_watch", OK, RLONG, 2,
     {
         {0, sizeof(int), SYSARG_INLINED, DRSYS_TYPE_SIGNED_INT, .arg_name = "fd"},
         {1, sizeof(int), SYSARG_INLINED, DRSYS_TYPE_SIGNED_INT, .arg_name = "wd"},
     }
    },
    {{PACKNUM(256,294,-1,SYS_migrate_pages),0},"migrate_pages", OK, RLONG, 4,
     {
         /* XXX 2, sizeof(unsigned long), U, 3, sizeof(unsigned long), U, */
         {0, sizeof(pid_t), SYSARG_INLINED, DRSYS_TYPE_SIGNED_INT, .arg_name = "pid"},
         {1, sizeof(unsigned long), SYSARG_INLINED, DRSYS_TYPE_UNSIGNED_INT, .arg_name = "maxnode"},
         {2, sizeof(void *), SYSARG_INLINED, DRSYS_TYPE_POINTER, .arg_name = "old_nodes"},
         {3, sizeof(void *), SYSARG_INLINED, DRSYS_TYPE_POINTER, .arg_name = "new_nodes"},
     }
    },
    {{PACKNUM(257,295,322,SYS_openat),0},"openat", OK, RLONG, 4,
     {
         {0, sizeof(int), SYSARG_INLINED, DRSYS_TYPE_SIGNED_INT, .arg_name = "dfd"},
         {1,0, R|CT, CSTRING, .arg_name = "filename"},
         {2, sizeof(int), SYSARG_INLINED, DRSYS_TYPE_SIGNED_INT, .arg_name = "flags"},
         {3, sizeof(mode_t), SYSARG_INLINED, DRSYS_TYPE_UNSIGNED_INT, .arg_name = "mode"},
     }
    },
    {{PACKNUM(258,296,323,SYS_mkdirat),0},"mkdirat", OK, RLONG, 3,
     {
         {0, sizeof(int), SYSARG_INLINED, DRSYS_TYPE_SIGNED_INT, .arg_name = "dfd"},
         {1,0, R|CT, CSTRING, .arg_name = "pathname"},
         {2, sizeof(mode_t), SYSARG_INLINED, DRSYS_TYPE_UNSIGNED_INT, .arg_name = "mode"},
     }
    },
    {{PACKNUM(259,297,324,SYS_mknodat),0},"mknodat", OK, RLONG, 4,
     {
         {0, sizeof(int), SYSARG_INLINED, DRSYS_TYPE_SIGNED_INT, .arg_name = "dfd"},
         {1,0, R|CT, CSTRING, .arg_name = "filename"},
         {2, sizeof(mode_t), SYSARG_INLINED, DRSYS_TYPE_UNSIGNED_INT, .arg_name = "mode"},
         {3, sizeof(unsigned int), SYSARG_INLINED, DRSYS_TYPE_UNSIGNED_INT, .arg_name = "dev"},
     }
    },
    {{PACKNUM(260,298,325,SYS_fchownat),0},"fchownat", OK, RLONG, 5,
     {
         {0, sizeof(int), SYSARG_INLINED, DRSYS_TYPE_SIGNED_INT, .arg_name = "dfd"},
         {1,0, R|CT, CSTRING, .arg_name = "filename"},
         {2, sizeof(uid_t), SYSARG_INLINED, DRSYS_TYPE_UNSIGNED_INT, .arg_name = "user"},
         {3, sizeof(gid_t), SYSARG_INLINED, DRSYS_TYPE_UNSIGNED_INT, .arg_name = "group"},
         {4, sizeof(int), SYSARG_INLINED, DRSYS_TYPE_SIGNED_INT, .arg_name = "flag"},
     }
    },
    {{PACKNUM(261,299,326,-1),0},"futimesat", OK, RLONG, 3,
     {
         {0, sizeof(int), SYSARG_INLINED, DRSYS_TYPE_SIGNED_INT, .arg_name = "dfd"},
         {1,0, R|CT, CSTRING, .arg_name = "filename"},
         {2,2 * sizeof(struct timeval), R, .arg_name = "utimes"},
     }
    },
#ifndef X64
    /* XXX i#1013: we'll need our own defs of stat64 for mixed-mode */
    {{PACKNUM(-1,300,327,SYS_fstatat64),0},"fstatat64", OK, RLONG, 4,
     {
         {0, sizeof(int), SYSARG_INLINED, DRSYS_TYPE_SIGNED_INT, .arg_name = "dfd"},
         {1,0, R|CT, CSTRING, .arg_name = "filename"},
         {2,sizeof(struct stat64),W, .arg_name = "statbuf"},
         {3, sizeof(int), SYSARG_INLINED, DRSYS_TYPE_SIGNED_INT, .arg_name = "flag"},
     }
    },
#endif
    {{PACKNUM(263,301,328,SYS_unlinkat),0},"unlinkat", OK, RLONG, 3,
     {
         {0, sizeof(int), SYSARG_INLINED, DRSYS_TYPE_SIGNED_INT, .arg_name = "dfd"},
         {1,0, R|CT, CSTRING, .arg_name = "pathname"},
         {2, sizeof(int), SYSARG_INLINED, DRSYS_TYPE_SIGNED_INT, .arg_name = "flag"},
     }
    },
    {{PACKNUM(264,302,329,SYS_renameat),0},"renameat", OK, RLONG, 4,
     {
         {0, sizeof(int), SYSARG_INLINED, DRSYS_TYPE_SIGNED_INT, .arg_name = "olddfd"},
         {1,0, R|CT, CSTRING, .arg_name = "oldname"},
         {2, sizeof(int), SYSARG_INLINED, DRSYS_TYPE_SIGNED_INT, .arg_name = "newdfd"},
         {3,0, R|CT, CSTRING, .arg_name = "newname"},
     }
    },
    {{PACKNUM(265,303,330,SYS_linkat),0},"linkat", OK, RLONG, 5,
     {
         {0, sizeof(int), SYSARG_INLINED, DRSYS_TYPE_SIGNED_INT, .arg_name = "olddfd"},
         {1,0, R|CT, CSTRING, .arg_name = "oldname"},
         {2, sizeof(int), SYSARG_INLINED, DRSYS_TYPE_SIGNED_INT, .arg_name = "newdfd"},
         {3,0, R|CT, CSTRING, .arg_name = "newname"},
         {4, sizeof(int), SYSARG_INLINED, DRSYS_TYPE_SIGNED_INT, .arg_name = "flags"},
     }
    },
    {{PACKNUM(266,304,331,SYS_symlinkat),0},"symlinkat", OK, RLONG, 3,
     {
         {0,0, R|CT, CSTRING, .arg_name = "oldname"},
         {1, sizeof(int), SYSARG_INLINED, DRSYS_TYPE_SIGNED_INT, .arg_name = "newdfd"},
         {2,0, R|CT, CSTRING, .arg_name = "newname"},
     }
    },
    {{PACKNUM(267,305,332,SYS_readlinkat),0},"readlinkat", OK, RLONG, 4,
     {
         {0, sizeof(int), SYSARG_INLINED, DRSYS_TYPE_SIGNED_INT, .arg_name = "dfd"},
         {1,0, R|CT, CSTRING, .arg_name = "pathname"},
         {2, -3, W, .arg_name = "buf"},
         {2, RET, W},
         {3, sizeof(int), SYSARG_INLINED, DRSYS_TYPE_SIGNED_INT, .arg_name = "bufsiz"},
     }
    },
    {{PACKNUM(268,306,333,SYS_fchmodat),0},"fchmodat", OK, RLONG, 3,
     {
         {0, sizeof(int), SYSARG_INLINED, DRSYS_TYPE_SIGNED_INT, .arg_name = "dfd"},
         {1,0, R|CT, CSTRING, .arg_name = "filename"},
         {2, sizeof(mode_t), SYSARG_INLINED, DRSYS_TYPE_UNSIGNED_INT, .arg_name = "mode"},
     }
    },
    {{PACKNUM(269,307,334,SYS_faccessat),0},"faccessat", OK, RLONG, 3,
     {
         {0, sizeof(int), SYSARG_INLINED, DRSYS_TYPE_SIGNED_INT, .arg_name = "dfd"},
         {1,0, R|CT, CSTRING, .arg_name = "filename"},
         {2, sizeof(int), SYSARG_INLINED, DRSYS_TYPE_SIGNED_INT, .arg_name = "mode"},
     }
    },
    {{PACKNUM(270,308,335,SYS_pselect6),0},"pselect6", OK, RLONG, 6,
     {
         /* special-cased below */
         {0, sizeof(int), SYSARG_INLINED, DRSYS_TYPE_SIGNED_INT, .arg_name = "n"},
         {1, sizeof(void *), SYSARG_INLINED, DRSYS_TYPE_POINTER, .arg_name = "inp"},
         {2, sizeof(void *), SYSARG_INLINED, DRSYS_TYPE_POINTER, .arg_name = "outp"},
         {3, sizeof(void *), SYSARG_INLINED, DRSYS_TYPE_POINTER, .arg_name = "exp"},
         {4, sizeof(void *), SYSARG_INLINED, DRSYS_TYPE_POINTER, .arg_name = "tsp"},
         {5, sizeof(void *), SYSARG_INLINED, DRSYS_TYPE_POINTER, .arg_name = "sig"},
     }
    },
    {{PACKNUM(271,309,336,SYS_ppoll),0},"ppoll", OK, RLONG, 5,
     {
         /* XXX 0, sizeof(struct pollfd), U,{2, sizeof(struct timespec), R},
          * {3, sizeof(kernel_sigset_t), R}, 3,
          * ****** special-case:  (Addr)(&ufds[i].revents), sizeof(ufds[i].revents), R,
          */
         {0, sizeof(void *), SYSARG_INLINED, DRSYS_TYPE_POINTER, .arg_name = "ufds"},
         {1, sizeof(unsigned int), SYSARG_INLINED, DRSYS_TYPE_UNSIGNED_INT, .arg_name = "nfds"},
         {2, sizeof(void *), SYSARG_INLINED, DRSYS_TYPE_POINTER, .arg_name = "tsp"},
         {3, sizeof(void *), SYSARG_INLINED, DRSYS_TYPE_POINTER, .arg_name = "sigmask"},
         {4, sizeof(size_t), SYSARG_INLINED, DRSYS_TYPE_UNSIGNED_INT, .arg_name = "sigsetsize"},
     }
    },
    {{PACKNUM(272,310,337,SYS_unshare),0},"unshare", OK, RLONG, 1,
     {
         {0, sizeof(unsigned long), SYSARG_INLINED, DRSYS_TYPE_UNSIGNED_INT, .arg_name = "unshare_flags"},
     }
    },
    {{PACKNUM(273,311,338,SYS_set_robust_list),0},"set_robust_list", OK, RLONG, 2,
     {
         {0, -1, R, .arg_name = "head"},
         {1, sizeof(size_t), SYSARG_INLINED, DRSYS_TYPE_UNSIGNED_INT, .arg_name = "len"},
     }
    },
    {{PACKNUM(274,312,339,SYS_get_robust_list),0},"get_robust_list", OK, RLONG, 3,
     {
         /*XXX type: {{1, sizeof(struct robust_list_head), W},{2, sizeof(size_t), W},}*/
         {0, sizeof(int), SYSARG_INLINED, DRSYS_TYPE_SIGNED_INT, .arg_name = "pid"},
         {1, sizeof(void *), SYSARG_INLINED, DRSYS_TYPE_POINTER, .arg_name = "head_ptr"},
         {2, sizeof(void *), SYSARG_INLINED, DRSYS_TYPE_POINTER, .arg_name = "len_ptr"},
     }
    },
    {{PACKNUM(275,313,340,SYS_splice),0},"splice", OK, RLONG, 6,
     {
         /* XXX 1, sizeof(loff_t), U, 3, sizeof(loff_t), U, */
         {0, sizeof(int), SYSARG_INLINED, DRSYS_TYPE_SIGNED_INT, .arg_name = "fd_in"},
         {1, sizeof(void *), SYSARG_INLINED, DRSYS_TYPE_POINTER, .arg_name = "off_in"},
         {2, sizeof(int), SYSARG_INLINED, DRSYS_TYPE_SIGNED_INT, .arg_name = "fd_out"},
         {3, sizeof(void *), SYSARG_INLINED, DRSYS_TYPE_POINTER, .arg_name = "off_out"},
         {4, sizeof(size_t), SYSARG_INLINED, DRSYS_TYPE_UNSIGNED_INT, .arg_name = "len"},
         {5, sizeof(unsigned int), SYSARG_INLINED, DRSYS_TYPE_UNSIGNED_INT, .arg_name = "flags"},
     }
    },
#if defined(X64)
    {{PACKNUM(277,314,341,SYS_sync_file_range),0},"sync_file_range", OK, RLONG, 4,
     {
         {0, sizeof(int), SYSARG_INLINED, DRSYS_TYPE_SIGNED_INT, .arg_name = "fd"},
         {1, sizeof(loff_t), SYSARG_INLINED, DRSYS_TYPE_SIGNED_INT, .arg_name = "offset"},
         {2, sizeof(loff_t), SYSARG_INLINED, DRSYS_TYPE_SIGNED_INT, .arg_name = "nbytes"},
         {3, sizeof(unsigned int), SYSARG_INLINED, DRSYS_TYPE_UNSIGNED_INT, .arg_name = "flags"},
     }
    },
#elif defined(ARM)
    {{PACKNUM(277,314,341,SYS_sync_file_range),0},"sync_file_range", OK, RLONG, 6,
     {
         /* ARM calls sys_sync_file_range2, which takes flags second. */
         {0, sizeof(int), SYSARG_INLINED, DRSYS_TYPE_SIGNED_INT, .arg_name = "fd"},
         {1, sizeof(unsigned int), SYSARG_INLINED, DRSYS_TYPE_UNSIGNED_INT, .arg_name = "flags"},
         {2, sizeof(unsigned int), SYSARG_INLINED, DRSYS_TYPE_UNSIGNED_INT, .arg_name = "off_low"},
         {3, sizeof(unsigned int), SYSARG_INLINED, DRSYS_TYPE_UNSIGNED_INT, .arg_name = "off_hi"},
         {4, sizeof(unsigned int), SYSARG_INLINED, DRSYS_TYPE_UNSIGNED_INT, .arg_name = "n_low"},
         {5, sizeof(unsigned int), SYSARG_INLINED, DRSYS_TYPE_UNSIGNED_INT, .arg_name = "n_hi"},
     }
    },
#else
    {{PACKNUM(277,314,341,SYS_sync_file_range),0},"sync_file_range", OK, RLONG, 6,
     {
         {0, sizeof(int), SYSARG_INLINED, DRSYS_TYPE_SIGNED_INT, .arg_name = "fd"},
         {1, sizeof(unsigned int), SYSARG_INLINED, DRSYS_TYPE_UNSIGNED_INT, .arg_name = "off_low"},
         {2, sizeof(unsigned int), SYSARG_INLINED, DRSYS_TYPE_UNSIGNED_INT, .arg_name = "off_hi"},
         {3, sizeof(unsigned int), SYSARG_INLINED, DRSYS_TYPE_UNSIGNED_INT, .arg_name = "n_low"},
         {4, sizeof(unsigned int), SYSARG_INLINED, DRSYS_TYPE_UNSIGNED_INT, .arg_name = "n_hi"},
         {5, sizeof(int), SYSARG_INLINED, DRSYS_TYPE_SIGNED_INT, .arg_name = "flags"},
     }
    },
#endif
    {{PACKNUM(276,315,342,SYS_tee),0},"tee", OK, RLONG, 4,
     {
         {0, sizeof(int), SYSARG_INLINED, DRSYS_TYPE_SIGNED_INT, .arg_name = "fdin"},
         {1, sizeof(int), SYSARG_INLINED, DRSYS_TYPE_SIGNED_INT, .arg_name = "fdout"},
         {2, sizeof(size_t), SYSARG_INLINED, DRSYS_TYPE_UNSIGNED_INT, .arg_name = "len"},
         {3, sizeof(unsigned int), SYSARG_INLINED, DRSYS_TYPE_UNSIGNED_INT, .arg_name = "flags"},
     }
    },
    {{PACKNUM(278,316,343,SYS_vmsplice),0},"vmsplice", OK, RLONG, 4,
     {
         /* XXX 1, sizeof(struct iovec), U, */
         {0, sizeof(int), SYSARG_INLINED, DRSYS_TYPE_SIGNED_INT, .arg_name = "fd"},
         {1, sizeof(void *), SYSARG_INLINED, DRSYS_TYPE_POINTER, .arg_name = "uiov"},
         {2, sizeof(unsigned long), SYSARG_INLINED, DRSYS_TYPE_UNSIGNED_INT, .arg_name = "nr_segs"},
         {3, sizeof(unsigned int), SYSARG_INLINED, DRSYS_TYPE_UNSIGNED_INT, .arg_name = "flags"},
     }
    },
    {{PACKNUM(279,317,344,SYS_move_pages),0},"move_pages", OK, RLONG, 6,
     {
         /* XXX 2, sizeof(void), U, 3, sizeof(int), U, 4, sizeof(int), U, */
         {0, sizeof(pid_t), SYSARG_INLINED, DRSYS_TYPE_SIGNED_INT, .arg_name = "pid"},
         {1, sizeof(unsigned long), SYSARG_INLINED, DRSYS_TYPE_UNSIGNED_INT, .arg_name = "nr_pages"},
         {2, sizeof(void *), SYSARG_INLINED, DRSYS_TYPE_POINTER, .arg_name = "pages"},
         {3, sizeof(void *), SYSARG_INLINED, DRSYS_TYPE_POINTER, .arg_name = "nodes"},
         {4, sizeof(void *), SYSARG_INLINED, DRSYS_TYPE_POINTER, .arg_name = "status"},
         {5, sizeof(int), SYSARG_INLINED, DRSYS_TYPE_SIGNED_INT, .arg_name = "flags"},
     }
    },
    {{PACKNUM(309,318,345,SYS_getcpu),0},"getcpu", OK, RLONG, 3,
     {
         /* XXX 0, sizeof(unsigned), U, 1, sizeof(unsigned), U, 2,
          * sizeof(struct getcpu_cache), U,
          */
         {0, sizeof(void *), SYSARG_INLINED, DRSYS_TYPE_POINTER, .arg_name = "cpup"},
         {1, sizeof(void *), SYSARG_INLINED, DRSYS_TYPE_POINTER, .arg_name = "nodep"},
         {2, sizeof(void *), SYSARG_INLINED, DRSYS_TYPE_POINTER, .arg_name = "unused"},
     }
    },
    {{PACKNUM(281,319,346,SYS_epoll_pwait),0},"epoll_pwait", OK, RLONG, 6,
     {
         {0, sizeof(int), SYSARG_INLINED, DRSYS_TYPE_SIGNED_INT, .arg_name = "epfd"},
         {1, -2, W|SYSARG_SIZE_IN_ELEMENTS, sizeof(struct epoll_event), .arg_name = "events"},
         {1, RET, W|SYSARG_SIZE_IN_ELEMENTS, sizeof(struct epoll_event)},
         {2, sizeof(int), SYSARG_INLINED, DRSYS_TYPE_SIGNED_INT, .arg_name = "maxevents"},
         {3, sizeof(int), SYSARG_INLINED, DRSYS_TYPE_SIGNED_INT, .arg_name = "timeout"},
         {4, sizeof(kernel_sigset_t), R, .arg_name = "sigmask"},
         {5, sizeof(size_t), SYSARG_INLINED, DRSYS_TYPE_UNSIGNED_INT, .arg_name = "sigsetsize"},
     }
    },
    {{PACKNUM(280,320,348,SYS_utimensat),0},"utimensat", OK, RLONG, 4,
     {
         {0, sizeof(int), SYSARG_INLINED, DRSYS_TYPE_SIGNED_INT, .arg_name = "dfd"},
         {1,0, R|CT, CSTRING, .arg_name = "filename"},
         {2,2 * sizeof(struct timespec), R, .arg_name = "utimes"},
         {3, sizeof(int), SYSARG_INLINED, DRSYS_TYPE_SIGNED_INT, .arg_name = "flags"},
     }
    },
    {{PACKNUM(282,321,349,-1),0},"signalfd", OK, RLONG, 3,
     {
         {0, sizeof(int), SYSARG_INLINED, DRSYS_TYPE_SIGNED_INT, .arg_name = "ufd"},
         {1, sizeof(kernel_sigset_t), R, .arg_name = "user_mask"},
         {2, sizeof(size_t), SYSARG_INLINED, DRSYS_TYPE_UNSIGNED_INT, .arg_name = "sizemask"},
     }
    },
    {{PACKNUM(283,322,350,SYS_timerfd_create),0},"timerfd_create", OK, RLONG, 2,
     {
         {0, sizeof(int), SYSARG_INLINED, DRSYS_TYPE_SIGNED_INT, .arg_name = "clockid"},
         {1, sizeof(int), SYSARG_INLINED, DRSYS_TYPE_SIGNED_INT, .arg_name = "flags"},
     }
    },
    {{PACKNUM(284,323,351,-1),0},"eventfd", OK, RLONG, 1,
     {
         {0, sizeof(unsigned int), SYSARG_INLINED, DRSYS_TYPE_UNSIGNED_INT, .arg_name = "count"},
     }
    },
#if defined(X64)
    {{PACKNUM(285,324,352,SYS_fallocate),0},"fallocate", OK, RLONG, 4,
     {
         {0, sizeof(int), SYSARG_INLINED, DRSYS_TYPE_SIGNED_INT, .arg_name = "fd"},
         {1, sizeof(int), SYSARG_INLINED, DRSYS_TYPE_SIGNED_INT, .arg_name = "mode"},
         {2, sizeof(loff_t), SYSARG_INLINED, DRSYS_TYPE_SIGNED_INT, .arg_name = "offset"},
         {3, sizeof(loff_t), SYSARG_INLINED, DRSYS_TYPE_SIGNED_INT, .arg_name = "len"},
     }
    },
#elif defined(ARM)
    {{PACKNUM(285,324,352,SYS_fallocate),0},"fallocate", OK, RLONG, 6,
     {
         {0, sizeof(int), SYSARG_INLINED, DRSYS_TYPE_SIGNED_INT, .arg_name = "fd"},
         {1, sizeof(int), SYSARG_INLINED, DRSYS_TYPE_SIGNED_INT, .arg_name = "mode"},
         {2, sizeof(unsigned int), SYSARG_INLINED, DRSYS_TYPE_UNSIGNED_INT, .arg_name = "offset_lo"},
         {3, sizeof(unsigned int), SYSARG_INLINED, DRSYS_TYPE_UNSIGNED_INT, .arg_name = "offset_hi"},
         {4, sizeof(unsigned int), SYSARG_INLINED, DRSYS_TYPE_UNSIGNED_INT, .arg_name = "len_lo"},
         {5, sizeof(unsigned int), SYSARG_INLINED, DRSYS_TYPE_UNSIGNED_INT, .arg_name = "len_hi"},
     }
    },
#else
    {{PACKNUM(285,324,352,SYS_fallocate),0},"fallocate", OK, RLONG, 6,
     {
         {0, sizeof(int), SYSARG_INLINED, DRSYS_TYPE_SIGNED_INT, .arg_name = "fd"},
         {1, sizeof(int), SYSARG_INLINED, DRSYS_TYPE_SIGNED_INT, .arg_name = "mode"},
         {2, sizeof(unsigned int), SYSARG_INLINED, DRSYS_TYPE_UNSIGNED_INT, .arg_name = "offset_lo"},
         {3, sizeof(unsigned int), SYSARG_INLINED, DRSYS_TYPE_UNSIGNED_INT, .arg_name = "offset_hi"},
         {4, sizeof(unsigned int), SYSARG_INLINED, DRSYS_TYPE_UNSIGNED_INT, .arg_name = "len_lo"},
         {5, sizeof(unsigned int), SYSARG_INLINED, DRSYS_TYPE_UNSIGNED_INT, .arg_name = "len_hi"},
     }
    },
#endif
    {{PACKNUM(286,325,353,SYS_timerfd_settime),0},"timerfd_settime", OK, RLONG, 4,
     {
         {0, sizeof(int), SYSARG_INLINED, DRSYS_TYPE_SIGNED_INT, .arg_name = "ufd"},
         {1, sizeof(int), SYSARG_INLINED, DRSYS_TYPE_SIGNED_INT, .arg_name = "flags"},
         {2, sizeof(struct itimerspec), R, .arg_name = "utmr"},
         {3, sizeof(struct itimerspec), W, .arg_name = "otmr"},
     }
    },
    {{PACKNUM(287,326,354,SYS_timerfd_gettime),0},"timerfd_gettime", OK, RLONG, 2,
     {
         {0, sizeof(int), SYSARG_INLINED, DRSYS_TYPE_SIGNED_INT, .arg_name = "ufd"},
         {1, sizeof(struct itimerspec), W, .arg_name = "otmr"},
     }
    },
    {{PACKNUM(289,327,355,SYS_signalfd4),0},"signalfd4", OK, RLONG, 4,
     {
         /* XXX 1, sizeof(kernel_sigset_t), U, */
         {0, sizeof(int), SYSARG_INLINED, DRSYS_TYPE_SIGNED_INT, .arg_name = "ufd"},
         {1, sizeof(void *), SYSARG_INLINED, DRSYS_TYPE_POINTER, .arg_name = "user_mask"},
         {2, sizeof(size_t), SYSARG_INLINED, DRSYS_TYPE_UNSIGNED_INT, .arg_name = "sizemask"},
         {3, sizeof(int), SYSARG_INLINED, DRSYS_TYPE_SIGNED_INT, .arg_name = "flags"},
     }
    },
    {{PACKNUM(290,328,356,SYS_eventfd2),0},"eventfd2", OK, RLONG, 2,
     {
         {0, sizeof(unsigned int), SYSARG_INLINED, DRSYS_TYPE_UNSIGNED_INT, .arg_name = "count"},
         {1, sizeof(int), SYSARG_INLINED, DRSYS_TYPE_SIGNED_INT, .arg_name = "flags"},
     }
    },
    {{PACKNUM(291,329,357,SYS_epoll_create1),0},"epoll_create1", OK, RLONG, 1,
     {
         {0, sizeof(int), SYSARG_INLINED, DRSYS_TYPE_SIGNED_INT, .arg_name = "flags"},
     }
    },
    {{PACKNUM(292,330,358,SYS_dup3),0},"dup3", OK, RLONG, 3,
     {
         {0, sizeof(unsigned int), SYSARG_INLINED, DRSYS_TYPE_UNSIGNED_INT, .arg_name = "oldfd"},
         {1, sizeof(unsigned int), SYSARG_INLINED, DRSYS_TYPE_UNSIGNED_INT, .arg_name = "newfd"},
         {2, sizeof(int), SYSARG_INLINED, DRSYS_TYPE_SIGNED_INT, .arg_name = "flags"},
     }
    },
    {{PACKNUM(293,331,359,SYS_pipe2),0},"pipe2", OK, RLONG, 2,
     {
         {0, sizeof(int)*2, W, .arg_name = "fildes"},
         {1, sizeof(int), SYSARG_INLINED, DRSYS_TYPE_SIGNED_INT, .arg_name = "flags"},
     }
    },
    {{PACKNUM(294,332,360,SYS_inotify_init1),0},"inotify_init1", OK, RLONG, 1,
     {
         {0, sizeof(int), SYSARG_INLINED, DRSYS_TYPE_SIGNED_INT, .arg_name = "flags"},
     }
    },

    /* XXX i#1019: fill these new syscalls in */
    {{PACKNUM(295,333,361,SYS_preadv),0},"preadv", UNKNOWN, RLONG, 0, },
    {{PACKNUM(296,334,362,SYS_pwritev),0},"pwritev", UNKNOWN, RLONG, 0, },
    {{PACKNUM(297,335,363,SYS_rt_tgsigqueueinfo),0},"rt_tgsigqueueinfo", UNKNOWN,
      RLONG, 0, },
    {{PACKNUM(298,336,364,SYS_perf_event_open),0},"perf_event_open", UNKNOWN, RLONG,
      0, },
    {{PACKNUM(299,337,365,SYS_recvmmsg),0},"recvmmsg", UNKNOWN, RLONG, 0, },
    {{PACKNUM(300,338,367,SYS_fanotify_init),0},"fanotify_init", UNKNOWN, RLONG, 0, },
    {{PACKNUM(301,339,368,SYS_fanotify_mark),0},"fanotify_mark", UNKNOWN, RLONG, 0, },
    {{PACKNUM(302,340,369,SYS_prlimit64),0},"prlimit64", OK, RLONG, 4,
     {
         {0, sizeof(pid_t), SYSARG_INLINED, DRSYS_TYPE_SIGNED_INT, .arg_name = "pid"},
         {1, sizeof(int), SYSARG_INLINED, DRSYS_TYPE_SIGNED_INT, .arg_name = "resource"},
         {2, sizeof(struct rlimit), R, .arg_name = "new_rlim"},
         {3, sizeof(struct rlimit), W, .arg_name = "old_rlim"},
     }
    },
    {{PACKNUM(303,341,370,SYS_name_to_handle_at),0},"name_to_handle_at", UNKNOWN,
      RLONG, 0, },
    {{PACKNUM(304,342,371,SYS_open_by_handle_at),0},"open_by_handle_at", UNKNOWN,
      RLONG, 0, },
    {{PACKNUM(305,343,372,SYS_clock_adjtime),0},"clock_adjtime", UNKNOWN, RLONG, 0, },
    {{PACKNUM(306,344,373,SYS_syncfs),0},"syncfs", OK, RLONG, 1,
     {
         {0, sizeof(int),SYSARG_INLINED, DRSYS_TYPE_SIGNED_INT, .arg_name = "fd"},
     }
    },
    {{PACKNUM(307,345,374,SYS_sendmmsg),0},"sendmmsg", UNKNOWN, RLONG, 0, },
    {{PACKNUM(308,346,375,SYS_setns),0},"setns", UNKNOWN, RLONG, 0, },
    {{PACKNUM(310,347,376,SYS_process_vm_readv),0},"process_vm_readv", OK, RLONG, 6,
     {
         {0, sizeof(pid_t), SYSARG_INLINED, DRSYS_TYPE_UNSIGNED_INT, .arg_name = "pid"},
         {1, -2, R|SYSARG_SIZE_IN_ELEMENTS, sizeof(struct iovec), .arg_name = "lvec"},
         {2, sizeof(unsigned long), SYSARG_INLINED, DRSYS_TYPE_UNSIGNED_INT, .arg_name = "liovcnt"},
         {3, -4, R|SYSARG_SIZE_IN_ELEMENTS, sizeof(struct iovec), .arg_name = "rvec"},
         {4, sizeof(unsigned long), SYSARG_INLINED, DRSYS_TYPE_UNSIGNED_INT, .arg_name = "riovcnt"},
         {5, sizeof(int), SYSARG_INLINED, DRSYS_TYPE_SIGNED_INT, .arg_name = "flags"},
     }
    },
    {{PACKNUM(311,348,377,SYS_process_vm_writev),0},"process_vm_writev", OK, RLONG, 6,
     {
         {0, sizeof(pid_t), SYSARG_INLINED, DRSYS_TYPE_UNSIGNED_INT, .arg_name = "pid"},
         {1, -2, R|SYSARG_SIZE_IN_ELEMENTS, sizeof(struct iovec), .arg_name = "lvec"},
         {2, sizeof(unsigned long), SYSARG_INLINED, DRSYS_TYPE_UNSIGNED_INT, .arg_name = "liovcnt"},
         {3, -4, R|SYSARG_SIZE_IN_ELEMENTS, sizeof(struct iovec), .arg_name = "rvec"},
         {4, sizeof(unsigned long), SYSARG_INLINED, DRSYS_TYPE_UNSIGNED_INT, .arg_name = "riovcnt"},
         {5, sizeof(int), SYSARG_INLINED, DRSYS_TYPE_SIGNED_INT, .arg_name = "flags"},
     }
    },
    {{PACKNUM(312,349,-1,SYS_kcmp),0},"kcmp", UNKNOWN, RLONG, 0, },
    {{PACKNUM(313,350,-1,SYS_finit_module),0},"finit_module", OK, RLONG, 3,
     {
         {0, sizeof(int), SYSARG_INLINED, DRSYS_TYPE_SIGNED_INT, .arg_name = "fd"},
         {1, 0, R|CT, CSTRING, .arg_name = "uargs"},
         {2, sizeof(int), SYSARG_INLINED, DRSYS_TYPE_SIGNED_INT, .arg_name = "flags"},
     }
    },
    /* TODO: Fill in the ones in between. */
    {{PACKNUM(318,355,384,SYS_getrandom),0},"getrandom", OK, RLONG, 3,
     {
         {0, -1, W, .arg_name = "ubuf"},
         {1, sizeof(size_t), SYSARG_INLINED, DRSYS_TYPE_SIGNED_INT, .arg_name = "len"},
         {2, sizeof(int), SYSARG_INLINED, DRSYS_TYPE_SIGNED_INT, .arg_name = "flags"},
     }
    },
    {{PACKNUM(334,386,398,SYS_rseq),0},"rseq", OK, RLONG, 4,
     {
         {0, -1, R, .arg_name = "rseq"},
         {1, sizeof(int), SYSARG_INLINED, DRSYS_TYPE_SIGNED_INT, .arg_name = "rseq_len"},
         {2, sizeof(int), SYSARG_INLINED, DRSYS_TYPE_SIGNED_INT, .arg_name = "flags"},
         {3, sizeof(int), SYSARG_INLINED, DRSYS_TYPE_SIGNED_INT, .arg_name = "sig"},
     }
    },

    /**************************************************/
    /* 64-bit only (some are on ARM too) */
    {{PACKNUM(29,-1,307,SYS_shmget),0},"shmget", OK, RLONG, 3,
     {
         {0, sizeof(key_t), SYSARG_INLINED, DRSYS_TYPE_SIGNED_INT, .arg_name = "key"},
         {1, sizeof(size_t), SYSARG_INLINED, DRSYS_TYPE_UNSIGNED_INT, .arg_name = "size"},
         {2, sizeof(int), SYSARG_INLINED, DRSYS_TYPE_SIGNED_INT, .arg_name = "shmflg"},
     }
    },
    {{PACKNUM(30,-1,305,SYS_shmat),0},"shmat", OK, RLONG, 3,
     {
         /*XXX i#1018: mark the shared mem as defined*/
         {0, sizeof(int), SYSARG_INLINED, DRSYS_TYPE_SIGNED_INT, .arg_name = "shmid"},
         {1, sizeof(void *), SYSARG_INLINED, DRSYS_TYPE_POINTER, .arg_name = "shmaddr"},
         {2, sizeof(int), SYSARG_INLINED, DRSYS_TYPE_SIGNED_INT, .arg_name = "shmflg"},
     }
    },
    {{PACKNUM(31,-1,308,SYS_shmctl),0},"shmctl", OK, RLONG, 3,
     {
         /*special-cased*/
         {0, sizeof(int), SYSARG_INLINED, DRSYS_TYPE_SIGNED_INT, .arg_name = "shmid"},
         {1, sizeof(int), SYSARG_INLINED, DRSYS_TYPE_SIGNED_INT, .arg_name = "cmd"},
         {2, sizeof(void *), SYSARG_INLINED, DRSYS_TYPE_POINTER, .arg_name = "buf"},
     }
    },
    {{PACKNUM(41,-1,281,SYS_socket),0},"socket", OK, RLONG, 3,
     {
         {0, sizeof(int), SYSARG_INLINED, DRSYS_TYPE_SIGNED_INT, .arg_name = "family"},
         {1, sizeof(int), SYSARG_INLINED, DRSYS_TYPE_SIGNED_INT, .arg_name = "type"},
         {2, sizeof(int), SYSARG_INLINED, DRSYS_TYPE_SIGNED_INT, .arg_name = "protocol"},
     }
    },
    {{PACKNUM(42,-1,283,SYS_connect),0},"connect", OK, RLONG, 3,
     {
         {0, sizeof(int), SYSARG_INLINED, DRSYS_TYPE_SIGNED_INT, .arg_name = "fd"},
         {1, -2, R|CT, SYSARG_TYPE_SOCKADDR, .arg_name = "uservaddr"},
         {2, sizeof(int), SYSARG_INLINED, DRSYS_TYPE_SIGNED_INT, .arg_name = "addrlen"},
     }
    },
    {{PACKNUM(43,-1,285,SYS_accept),0},"accept", OK, RLONG, 3,
     {
         {0, sizeof(int), SYSARG_INLINED, DRSYS_TYPE_SIGNED_INT, .arg_name = "fd"},
         {1, -2, WI|CT, SYSARG_TYPE_SOCKADDR, .arg_name = "upeer_sockaddr"},
         {2, sizeof(socklen_t), W|HT, DRSYS_TYPE_UNSIGNED_INT, .arg_name = "upeer_addrlen"},
     }
    },
    {{PACKNUM(44,-1,290,SYS_sendto),0},"sendto", OK, RLONG, 6,
     {
         {0, sizeof(int), SYSARG_INLINED, DRSYS_TYPE_SIGNED_INT, .arg_name = "fd"},
         {1, -2, R, .arg_name = "buff"},
         {2, sizeof(size_t), SYSARG_INLINED, DRSYS_TYPE_UNSIGNED_INT, .arg_name = "len"},
         {3, sizeof(unsigned int), SYSARG_INLINED, DRSYS_TYPE_UNSIGNED_INT, .arg_name = "flags"},
         {4, -5, R|CT, SYSARG_TYPE_SOCKADDR, .arg_name = "addr"},
         {5, sizeof(socklen_t), SYSARG_INLINED, DRSYS_TYPE_UNSIGNED_INT, .arg_name = "addr_len"},
     }
    },
    {{PACKNUM(45,-1,292,SYS_recvfrom),0},"recvfrom", OK, RLONG, 6,
     {
         {0, sizeof(int), SYSARG_INLINED, DRSYS_TYPE_SIGNED_INT, .arg_name = "fd"},
         {1, -2, W, .arg_name = "ubuf"},
         {2, sizeof(size_t), SYSARG_INLINED, DRSYS_TYPE_UNSIGNED_INT, .arg_name = "size"},
         {3, sizeof(unsigned int), SYSARG_INLINED, DRSYS_TYPE_UNSIGNED_INT, .arg_name = "flags"},
         {4, -5, WI|CT, SYSARG_TYPE_SOCKADDR, .arg_name = "addr"},
         {5, sizeof(socklen_t), R|W|HT|SYSARG_IGNORE_IF_PREV_NULL,
           DRSYS_TYPE_UNSIGNED_INT, .arg_name = "addr_len"},
     }
    },
    {{PACKNUM(46,-1,296,SYS_sendmsg),0},"sendmsg", OK, RLONG, 3,
     {
         {0, sizeof(int), SYSARG_INLINED, DRSYS_TYPE_SIGNED_INT, .arg_name = "fd"},
         {1, sizeof(struct msghdr), R|CT, SYSARG_TYPE_MSGHDR, .arg_name = "msg"},
         {2, sizeof(unsigned int), SYSARG_INLINED, DRSYS_TYPE_UNSIGNED_INT, .arg_name = "flags"},
     }
    },
    {{PACKNUM(47,-1,297,SYS_recvmsg),0},"recvmsg", OK, RLONG, 3,
     {
         {0, sizeof(int), SYSARG_INLINED, DRSYS_TYPE_SIGNED_INT, .arg_name = "fd"},
         {1, sizeof(struct msghdr), W|CT, SYSARG_TYPE_MSGHDR, .arg_name = "msg"},
         {2, sizeof(unsigned int), SYSARG_INLINED, DRSYS_TYPE_UNSIGNED_INT, .arg_name = "flags"},
     }
    },
    {{PACKNUM(48,-1,293,SYS_shutdown),0},"shutdown", OK, RLONG, 2,
     {
         {0, sizeof(int), SYSARG_INLINED, DRSYS_TYPE_SIGNED_INT, .arg_name = "fd"},
         {1, sizeof(int), SYSARG_INLINED, DRSYS_TYPE_SIGNED_INT, .arg_name = "how"},
     }
    },
    {{PACKNUM(49,-1,282,SYS_bind),0},"bind", OK, RLONG, 3,
     {
         {0, sizeof(int), SYSARG_INLINED, DRSYS_TYPE_SIGNED_INT, .arg_name = "fd"},
         {1, -2, R|CT, SYSARG_TYPE_SOCKADDR, .arg_name = "umyaddr"},
         {2, sizeof(int), SYSARG_INLINED, DRSYS_TYPE_SIGNED_INT, .arg_name = "addrlen"},
     }
    },
    {{PACKNUM(50,-1,284,SYS_listen),0},"listen", OK, RLONG, 2,
     {
         {0, sizeof(int), SYSARG_INLINED, DRSYS_TYPE_SIGNED_INT, .arg_name = "fd"},
         {1, sizeof(int), SYSARG_INLINED, DRSYS_TYPE_SIGNED_INT, .arg_name = "backlog"},
     }
    },
    {{PACKNUM(51,-1,286,SYS_getsockname),0},"getsockname", OK, RLONG, 3,
     {
         {0, sizeof(int), SYSARG_INLINED, DRSYS_TYPE_SIGNED_INT, .arg_name = "fd"},
         {1, -2, WI|CT, SYSARG_TYPE_SOCKADDR, .arg_name = "usockaddr"},
         {2, sizeof(socklen_t), W|HT, DRSYS_TYPE_UNSIGNED_INT, .arg_name = "usockaddr_len"},
     }
    },
    {{PACKNUM(52,-1,287,SYS_getpeername),0},"getpeername", OK, RLONG, 3,
     {
         {0, sizeof(int), SYSARG_INLINED, DRSYS_TYPE_SIGNED_INT, .arg_name = "fd"},
         {1, -2, WI|CT, SYSARG_TYPE_SOCKADDR, .arg_name = "usockaddr"},
         {2, sizeof(socklen_t), W|HT, DRSYS_TYPE_UNSIGNED_INT, .arg_name = "usockaddr_len"},
     }
    },
    {{PACKNUM(53,-1,288,SYS_socketpair),0},"socketpair", OK, RLONG, 4,
     {
         {0, sizeof(int), SYSARG_INLINED, DRSYS_TYPE_SIGNED_INT, .arg_name = "family"},
         {1, sizeof(int), SYSARG_INLINED, DRSYS_TYPE_SIGNED_INT, .arg_name = "type"},
         {2, sizeof(int), SYSARG_INLINED, DRSYS_TYPE_SIGNED_INT, .arg_name = "protocol"},
         {3,2*sizeof(int), W, .arg_name = "usockvec"},
     }
    },
    {{PACKNUM(54,-1,294,SYS_setsockopt),0},"setsockopt", OK, RLONG, 5,
     {
         {0, sizeof(int), SYSARG_INLINED, DRSYS_TYPE_SIGNED_INT, .arg_name = "fd"},
         {1, sizeof(int), SYSARG_INLINED, DRSYS_TYPE_SIGNED_INT, .arg_name = "level"},
         {2, sizeof(int), SYSARG_INLINED, DRSYS_TYPE_SIGNED_INT, .arg_name = "optname"},
         {3, -4, R, .arg_name = "optval"},
         {4, sizeof(int), SYSARG_INLINED, DRSYS_TYPE_SIGNED_INT, .arg_name = "optlen"},
     }
    },
    {{PACKNUM(55,-1,295,SYS_getsockopt),0},"getsockopt", OK, RLONG, 5,
     {
         {0, sizeof(int), SYSARG_INLINED, DRSYS_TYPE_SIGNED_INT, .arg_name = "fd"},
         {1, sizeof(int), SYSARG_INLINED, DRSYS_TYPE_SIGNED_INT, .arg_name = "level"},
         {2, sizeof(int), SYSARG_INLINED, DRSYS_TYPE_SIGNED_INT, .arg_name = "optname"},
         {3, -4, WI, .arg_name = "optval"},
         {4, sizeof(socklen_t), W|HT, DRSYS_TYPE_UNSIGNED_INT, .arg_name = "optlen"},
     }
    },
    {{PACKNUM(64,-1,299,SYS_semget),0},"semget", OK, RLONG, 3,
     {
         {0, sizeof(key_t), SYSARG_INLINED, DRSYS_TYPE_SIGNED_INT, .arg_name = "key"},
         {1, sizeof(int), SYSARG_INLINED, DRSYS_TYPE_SIGNED_INT, .arg_name = "nsems"},
         {2, sizeof(int), SYSARG_INLINED, DRSYS_TYPE_SIGNED_INT, .arg_name = "semflg"},
     }
    },
    {{PACKNUM(65,-1,298,SYS_semop),0},"semop", OK, RLONG, 3,
     {
         {0, sizeof(int), SYSARG_INLINED, DRSYS_TYPE_SIGNED_INT, .arg_name = "semid"},
         {1, -2, R|SYSARG_SIZE_IN_ELEMENTS, sizeof(struct sembuf), .arg_name = "tsops"},
         {2, sizeof(unsigned int), SYSARG_INLINED, DRSYS_TYPE_UNSIGNED_INT, .arg_name = "nsops"},
     }
    },
    {{PACKNUM(66,-1,300,SYS_semctl),0},"semctl", OK, RLONG, 4,
     {
         /*special-cased*/
         {0, sizeof(int), SYSARG_INLINED, DRSYS_TYPE_SIGNED_INT, .arg_name = "semid"},
         {1, sizeof(int), SYSARG_INLINED, DRSYS_TYPE_SIGNED_INT, .arg_name = "semnum"},
         {2, sizeof(int), SYSARG_INLINED, DRSYS_TYPE_SIGNED_INT, .arg_name = "cmd"},
         {3, sizeof(unsigned long), SYSARG_INLINED, DRSYS_TYPE_UNSIGNED_INT, .arg_name = "arg"},
     }
    },
    {{PACKNUM(67,-1,306,SYS_shmdt),0},"shmdt", OK, RLONG, 1,
     {
         /*XXX i#1018: mark the un-shared mem as unaddr*/
         {0, sizeof(void *), SYSARG_INLINED, DRSYS_TYPE_POINTER, .arg_name = "shmaddr"},
     }
    },
    {{PACKNUM(68,-1,303,SYS_msgget),0},"msgget", OK, RLONG, 2,
     {
         {0, sizeof(key_t), SYSARG_INLINED, DRSYS_TYPE_SIGNED_INT, .arg_name = "key"},
         {1, sizeof(int), SYSARG_INLINED, DRSYS_TYPE_SIGNED_INT, .arg_name = "msgflg"},
     }
    },
    {{PACKNUM(69,-1,301,SYS_msgsnd),0},"msgsnd", OK, RLONG, 4,
     {
         {0, sizeof(int), SYSARG_INLINED, DRSYS_TYPE_SIGNED_INT, .arg_name = "msqid"},
         {1, -2, R|CT, SYSARG_TYPE_MSGBUF, .arg_name = "msgp"},
         {2, sizeof(size_t), SYSARG_INLINED, DRSYS_TYPE_UNSIGNED_INT, .arg_name = "msgsz"},
         {3, sizeof(int), SYSARG_INLINED, DRSYS_TYPE_SIGNED_INT, .arg_name = "msgflg"},
     }
    },
    {{PACKNUM(70,-1,302,SYS_msgrcv),0},"msgrcv", OK, RLONG, 5,
     {
         {0, sizeof(int), SYSARG_INLINED, DRSYS_TYPE_SIGNED_INT, .arg_name = "msqid"},
         {1, -2, W|CT, SYSARG_TYPE_MSGBUF, .arg_name = "msgp"},
         {2, sizeof(size_t), SYSARG_INLINED, DRSYS_TYPE_UNSIGNED_INT, .arg_name = "msgsz"},
         {3, sizeof(long), SYSARG_INLINED, DRSYS_TYPE_SIGNED_INT, .arg_name = "msgtyp"},
         {4, sizeof(int), SYSARG_INLINED, DRSYS_TYPE_SIGNED_INT, .arg_name = "msgflg"},
     }
    },
    {{PACKNUM(71,-1,304,SYS_msgctl),0},"msgctl", OK, RLONG, 3,
     {
         /*special-cased*/
         {0, sizeof(int), SYSARG_INLINED, DRSYS_TYPE_SIGNED_INT, .arg_name = "msqid"},
         {1, sizeof(int), SYSARG_INLINED, DRSYS_TYPE_SIGNED_INT, .arg_name = "cmd"},
         {2, sizeof(void *), SYSARG_INLINED, DRSYS_TYPE_POINTER, .arg_name = "buf"},
     }
    },
    {{PACKNUM(158,384,-1,-1),0},"arch_prctl", OK, RLONG, 2,
     {
         /* 2nd arg is special-cased */
         {0, sizeof(int), SYSARG_INLINED, DRSYS_TYPE_SIGNED_INT, .arg_name = "option"},
         {1, sizeof(unsigned long), SYSARG_INLINED, DRSYS_TYPE_UNSIGNED_INT, .arg_name = "arg2"},
     }
    },
    /* XXX i#1019: fill these in (merge w/ 32-bit parallel entries above if nec) */
    {{PACKNUM(166,-1,-1,SYS_umount2),0},"umount2", UNKNOWN, RLONG, 0, },
    {{PACKNUM(174,-1,-1,-1),0},"create_module", UNKNOWN, RLONG, 0, },
    {{PACKNUM(177,-1,-1,-1),0},"get_kernel_syms", UNKNOWN, RLONG, 0, },
    {{PACKNUM(178,-1,-1,-1),0},"query_module", UNKNOWN, RLONG, 0, },
    {{PACKNUM(181,-1,-1,-1),0},"getpmsg", UNKNOWN, RLONG, 0, },
    {{PACKNUM(182,-1,-1,-1),0},"putpmsg", UNKNOWN, RLONG, 0, },
    {{PACKNUM(183,-1,-1,-1),0},"afs_syscall", UNKNOWN, RLONG, 0, },
    {{PACKNUM(184,-1,-1,-1),0},"tuxcall", UNKNOWN, RLONG, 0, },
    {{PACKNUM(185,-1,-1,-1),0},"security", UNKNOWN, RLONG, 0, },
    {{PACKNUM(214,-1,-1,-1),0},"epoll_ctl_old", UNKNOWN, RLONG, 0, },
    {{PACKNUM(215,-1,-1,-1),0},"epoll_wait_old", UNKNOWN, RLONG, 0, },
    {{PACKNUM(220,-1,-1,SYS_semtimedop),0},"semtimedop", OK, RLONG, 4,
     {
         {0, sizeof(int), SYSARG_INLINED, DRSYS_TYPE_SIGNED_INT, .arg_name = "semid"},
         {1,-2,R|SYSARG_SIZE_IN_ELEMENTS,sizeof(struct sembuf), .arg_name = "tsops"},
         {2, sizeof(unsigned int), SYSARG_INLINED, DRSYS_TYPE_UNSIGNED_INT, .arg_name = "nsops"},
         {3,sizeof(struct timespec),R, .arg_name = "timeout"},
     }
    },
    {{PACKNUM(236,-1,-1,-1),0},"vserver", UNKNOWN, RLONG, 0, },
    {{PACKNUM(262,-1,-1,SYS_newfstatat),0},"newfstatat", OK, RLONG, 4,
     {
         {0, sizeof(int), SYSARG_INLINED, DRSYS_TYPE_SIGNED_INT, .arg_name = "dfd"},
         {1,0, R|CT, CSTRING, .arg_name = "filename"},
         {2,sizeof(struct stat),W, .arg_name = "statbuf"},
         {3, sizeof(int), SYSARG_INLINED, DRSYS_TYPE_SIGNED_INT, .arg_name = "flag"},
     }
    },
    {{PACKNUM(288,-1,366,-1),0},"paccept", OK, RLONG, 4,
     {
         {0, sizeof(int), SYSARG_INLINED, DRSYS_TYPE_SIGNED_INT, .arg_name = "fd"},
         {1,-2,WI|CT,SYSARG_TYPE_SOCKADDR, .arg_name = "upeer_sockaddr"},
         {2,sizeof(int),W, DRSYS_TYPE_SIGNED_INT, .arg_name = "upeer_addrlen"},
         {3, sizeof(int), SYSARG_INLINED, DRSYS_TYPE_SIGNED_INT, .arg_name = "flags"},
     }
    }, /* == accept4 */
    {{PACKNUM(332,383,397,SYS_statx),0},"statx", OK, RLONG, 5,
     {
         {0, sizeof(int), SYSARG_INLINED, DRSYS_TYPE_SIGNED_INT, .arg_name = "dfd"},
         {1,0, R|CT, CSTRING, .arg_name = "filename"},
         {2, sizeof(unsigned int), SYSARG_INLINED, DRSYS_TYPE_UNSIGNED_INT, .arg_name = "flags"},
         {3, sizeof(unsigned int), SYSARG_INLINED, DRSYS_TYPE_UNSIGNED_INT, .arg_name = "mask"},
         {4,sizeof(struct statx),W, .arg_name = "buffer"},
     }
    },
#ifdef AARCHXX
    /**************************************************/
    /* ARM-only */
    {{PACKNUM(-1,-1,271,-1),0},"pciconfig_iobase", OK, RLONG, 3,
     {
         {0, sizeof(long), SYSARG_INLINED, DRSYS_TYPE_SIGNED_INT, .arg_name = "which"},
         {1, sizeof(long), SYSARG_INLINED, DRSYS_TYPE_UNSIGNED_INT, .arg_name = "bus"},
         {2, sizeof(long), SYSARG_INLINED, DRSYS_TYPE_UNSIGNED_INT, .arg_name = "devfn"},
     }
    },
    {{PACKNUM(-1,-1,272,-1),0},"pciconfig_read", OK, RLONG, 5,
     {
         {0, sizeof(long), SYSARG_INLINED, DRSYS_TYPE_UNSIGNED_INT, .arg_name = "bus"},
         {1, sizeof(long), SYSARG_INLINED, DRSYS_TYPE_UNSIGNED_INT, .arg_name = "dfn"},
         {2, sizeof(long), SYSARG_INLINED, DRSYS_TYPE_UNSIGNED_INT, .arg_name = "off"},
         {3, sizeof(long), SYSARG_INLINED, DRSYS_TYPE_UNSIGNED_INT, .arg_name = "len"},
         {4, -3, W, .arg_name = "buf"},
     }
    },
    {{PACKNUM(-1,-1,273,-1),0},"pciconfig_write", OK, RLONG, 5,
     {
         {0, sizeof(long), SYSARG_INLINED, DRSYS_TYPE_UNSIGNED_INT, .arg_name = "bus"},
         {1, sizeof(long), SYSARG_INLINED, DRSYS_TYPE_UNSIGNED_INT, .arg_name = "dfn"},
         {2, sizeof(long), SYSARG_INLINED, DRSYS_TYPE_UNSIGNED_INT, .arg_name = "off"},
         {3, sizeof(long), SYSARG_INLINED, DRSYS_TYPE_UNSIGNED_INT, .arg_name = "len"},
         {4, -3, R, .arg_name = "buf"},
     }
    },
    {{PACKNUM(-1,-1,289,-1),0},"send", OK, RLONG, 4,
     {
         /* Seems to have same 1st 4 args of sendto */
         {0, sizeof(int), SYSARG_INLINED, DRSYS_TYPE_SIGNED_INT, .arg_name = "fd"},
         {1, -2, R, .arg_name = "buff"},
         {2, sizeof(size_t), SYSARG_INLINED, DRSYS_TYPE_UNSIGNED_INT, .arg_name = "len"},
         {3, sizeof(unsigned int), SYSARG_INLINED, DRSYS_TYPE_UNSIGNED_INT, .arg_name = "flags"},
     }
    },
    {{PACKNUM(-1,-1,291,-1),0},"recv", OK, RLONG, 4,
     {
         /* Seems to have same 1st 4 args of recvfrom */
         {0, sizeof(int), SYSARG_INLINED, DRSYS_TYPE_SIGNED_INT, .arg_name = "fd"},
         {1, -2, W, .arg_name = "ubuf"},
         {2, sizeof(size_t), SYSARG_INLINED, DRSYS_TYPE_UNSIGNED_INT, .arg_name = "size"},
         {3, sizeof(unsigned int), SYSARG_INLINED, DRSYS_TYPE_UNSIGNED_INT, .arg_name = "flags"},
     }
    },
    {{PACKNUM(-1,-1,0x0f0001,-1),0},"breakpoint", OK, RLONG, 1,
     {
         /* Return value is this param: */
         {0, sizeof(reg_t), SYSARG_INLINED, DRSYS_TYPE_UNSIGNED_INT, .arg_name = "result"},
     }
    },
    {{PACKNUM(-1,-1,0x0f0002,-1),0},"cacheflush", OK, RLONG, 3,
     {
         /* arm_syscall() calls do_cache_op(start, end, flags). */
         {0, sizeof(void *), SYSARG_INLINED, DRSYS_TYPE_POINTER, .arg_name = "start"},
         {1, sizeof(void *), SYSARG_INLINED, DRSYS_TYPE_POINTER, .arg_name = "end"},
         {2, sizeof(int), SYSARG_INLINED, DRSYS_TYPE_SIGNED_INT, .arg_name = "flags"},
     }
    },
    {{PACKNUM(-1,-1,0x0f0003,-1),0},"usr26", OK, RLONG, 1,
     {
         /* Return value is this param: */
         {0, sizeof(reg_t), SYSARG_INLINED, DRSYS_TYPE_UNSIGNED_INT, .arg_name = "result"},
     }
    },
    {{PACKNUM(-1,-1,0x0f0004,-1),0},"usr32", OK, RLONG, 1,
     {
         /* Return value is this param: */
         {0, sizeof(reg_t), SYSARG_INLINED, DRSYS_TYPE_UNSIGNED_INT, .arg_name = "result"},
     }
    },
    {{PACKNUM(-1,-1,0x0f0005,-1),0},"settls", OK, RLONG, 1,
     {
         {0, sizeof(void *), SYSARG_INLINED, DRSYS_TYPE_POINTER, .arg_name = "tls"},
     }
    },
#endif

    /* XXX i#1019: add newly added linux syscalls */
};
/* clang-format on */

size_t count_syscall_info = sizeof(syscall_info) / sizeof(syscall_info[0]);
