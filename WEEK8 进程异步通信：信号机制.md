### WEEK8 进程异步通信：信号机制

------

> **重要**：在继续实验之前，请把`Makefile`第8行改为`STAGE  := week8`，并`make clean`

------

在开始实现文件系统之前，这一周我们来实现进程的**信号通信机制**。

**信号**机制，经常容易跟*信号量*机制混淆起来。这个多半是中文翻译的锅，看英文就会好区分得多：*信号机制：signal; 信号量机制：semaphore*。信号量前面已经实现过了([WEEK5]())，它是一种与资源统计相关的同步机制。而信号则是传递短消息的简单通信机制，通过发送指定信号来通知进程某个异步事件发生，以迫使进程执行信号处理程序。信号处理完毕后，被中断进程将恢复执行。

同中断相比，多数信号对用户态进程是可见的，可以被应用进程捕获。信号可以通过异常(硬中断)产生，如进程执行非法指令或段错误(大名鼎鼎的`Segmentation fault`)等，内核会发送`SIGKILL`或`SIGSEGV`信号；进程也可以发出信号，易实现进程同步与中止，如`SIGKILL`信号将强迫另一进程终止。我们的实验中主要模拟进程发出的信号。

信号一般分为操作系统标准信号和应用进程定义信号，这种机制模拟硬中断，但不分优先级，通信双方不必事先联系，简单且有效，但不能传送数据，故能力较弱。用户、内核和进程都能够生成和发送信号，比如通过`ctrl + C`终止程序就是通过信号机制实现的。在这周的实验中，我们模拟3中基本的操作系统标准信号：`SIGSTOP`, `SIGCONT`, `SIGKILL`；并且提供3个可供用户自定义的信号：`SIGUSR{1~3}`。

------

> **重要**：在继续实验之前，请把`Makefile`第8行改为`STAGE  := week8`，并`make clean`

### WEEK8 1 信号相关的数据结构

在实现信号机制的功能之前，我们需要先补全信号的基本数据结构。虽然在实验中我们实现的操作系统是个究极简化版，但是我们还是尽量与Linux的实现方式对齐。

首先在`kernel/include/proc.h`的`proc_t`中增加与信号相关的三个成员变量：

```c
typedef struct proc {
    ...

    // WEEK8-signal
    int sigblocked;                                         // 整型数，以位图的形式指示信号是否被阻塞。
    void (*sigaction[SIGNAL_NUM])(int, struct proc *);      // 函数指针数组，指示不同信号对应的处理函数。
    list_t sigpending_queue;                                // 等待队列，维护收到但还没有来得及处理的信号。
}
```



`sigblocked`是一个整型数，以**位图**的形式指示某个信号是否被阻塞。位图的每一位对应一个特定的信号。当某位为 1 时，表示该信号被阻塞，操作系统在信号到来时不会立即处理，而是将其推迟到信号被解除阻塞后再处理。

`sigaction`是一个函数指针数组，用于保存每个信号的对应处理函数。当一个信号到来且未被阻塞时，操作系统会根据信号编号查找相应的处理函数，并执行该函数。该数组的大小为`SIGNAL_NUM`，即信号的总数量，每个信号对应一个特定的处理函数。这里处理函数的类型统一处理成`void (*)(int, struct proc *)`，它的返回值是`void`，接收`int`和`prot_t *`作为参数。唔...这实际上是一种这种的处理，为了功能增加了`prot_t *`的参数，真实的Linux中只需要`int`一个参数就够了。实际上，用户可以通过`sigaction`更换信号的处理函数，用户视角下只需要传`int`参数即可，毕竟`prot_t`结构对用户也不可见。这一点现在指示顺便提一句，后面在细讲。

最后，`sigpending_queue`是一个等待队列，用来维护那些已发送到进程、但由于被阻塞而未能立即处理的信号。当信号被阻塞时，操作系统会将该信号添加到`sigpending_queue`中，直到信号解除阻塞后再进行处理。

此外，我们需要在系统中增加关于信号机制的宏定义。这些内容麻烦大家在`kernel/include`文件夹下新建一个`signal.h`文件，并在里面复制上如下内容：

```c
#ifndef __SIGNAL_H__
#define __SIGNAL_H__

#include "klib.h"

// WEEK8-signal
#define SIGNAL_NUM 6

#define SIGSTOP     0  // unblockable
#define SIGCONT     1  // unblockable
#define SIGKILL     2  // unblockable
#define SIGUSR1     3  // blockable, user-defined
#define SIGUSR2     4  // blockable, user-defined
#define SIGUSR3     5  // blockable, user-defined

#define SIG_BLOCK   0
#define SIG_UNBLOCK 1
#define SIG_SETMASK 2

#endif
```



`SIGNAL_NUM`代表操作系统支持的信号总数，我们这里实现的是一个简化版，只需要实现6个信号就可以了。对于大多数现代的Linux系统，信号的数量通常是 64 个，其中 31 个标准信号和实时信号。

从`SIGSTOP`到`SIGUSR3`就是具体的信号，前三个（`SIGSTOP`到`SIGKILL`）是操作系统提供的标准信号：`SIGSTOP`将一个进程（或线程）暂时挂起；`SIGCONT`唤醒一个挂起的进程（或线程）；`SIGKILL`直接杀死一个进程。我们假定这三个信号的处理是不可阻塞的，并且系统会尽可能快地处理它们。

后三个（`SIGUSR{1~3}`）就是供用户自定义的3个信号。它们可以被阻塞。操作系统也可以不及时处理它们。

最后的三个宏（`SIG_BLOCK`到`SIG_SETMASK`）则与设置信号阻塞（也就是`sigblocked`）有关，这个我们到了后面再细说。

最后，顺便在`kernel/include/proc.h`里面加上两个函数的声明：

```c
// WEEK8-signal
void do_signal(proc_t *proc);
void handle_signal(int signo, proc_t * proc);
```



------

> **代码任务1**
>
> 1. 按要求修改`kernel/include/proc.h`中的`proc_t`控制块数据结构，增加`sigblocked`, `sigaction`, `sigpending_queue`成员变量；
> 2. 按要求增加文件`kernel/include/signal.h`，定义与信号有关的宏；
> 3. 按要求在`kernel/include/proc.h`中增加`do_signal`和`handle_signal`的函数声明。

### WEEK8 2 信号机制的处理流程

实现信号处理首先需要了解信号机制的处理流程。

在操作系统中，信号机制允许内核与进程之间、进程与进程之间的异步通信。当进程接收到一个信号时，操作系统会根据进程的信号处理机制来处理这个信号。处理流程大致分为以下几个步骤：

**1. 信号的产生**

信号可以由多种方式产生，例如：

- 用户进程通过`kill()`系统调用向自身或其他进程发送信号。*所以上一周我们实现的`kill`系统调用是一个望文生义的简化版，调用`kill`就是杀死一个进程。但实际上，在Linux系统中`kill`用来发送信号，只有当发送的信号恰好是`SIGKILL`时，才会杀死指定的进程。* 我们后面需要修改`kill`系统调用的实现。
- 硬件异常（如段错误 `SIGSEGV`、浮点运算错误 `SIGFPE`）会触发相应的信号。在我们的实验中我们不考虑这种情况，我们假设所有的信号都是用户进程通过`kill`发出的。
- 用户终端输入某些控制命令（如 `Ctrl+C` 触发 `SIGINT`）。我们也不考虑这种情况。实际上实现一个`Ctrl+C`倒是蛮有趣的，但是如果我们的系统可以接收`Ctrl+C`信号了，我们又该怎样关掉`QEMU`模拟器呢？想想还是算了...
- 内核中某些系统事件，如定时器触发`SIGALRM`。这一周的实验也不考虑这种情况，期中可能有考试压力，给大家减少一点任务量。
- 内核对进程状态的监控，可能通过`SIGCHLD`通知父进程子进程的结束。现实中`SIGCHILD`经常被阻塞掉，我们干脆就不写了...

当信号被产生时，它会被记录在目标进程的 **信号等待队列（`sigpending_queue`）** 中。

**2. 信号的阻塞**

在信号等待处理之前，进程可以通过信号屏蔽字（`sigblocked`）来决定是否屏蔽某个信号。如果该信号对应的位在`sigblocked`中被设置，信号会被阻塞，直到信号解除阻塞为止。这时信号会暂时保留在`sigpending_queue`中。

进程可以使用`sigprocmask()`系统调用来阻塞或解除阻塞某些信号。这个系统调用我们会在后面实现。

**3. 信号的处理**

当信号不再被阻塞，内核会在合适的时机执行信号的处理过程：

1. **用户自定义处理函数**： 如果进程通过`sigaction()`系统调用为该信号设置了自定义的处理函数（存储在`proc_t`中的`sigaction[]`数组中），内核会在信号触发时调用该函数。自定义处理函数可以执行任何用户定义的操作，例如输出消息、修改状态等。
2. **默认处理**： 如果进程没有为信号设置自定义处理函数，内核会按照信号的**默认行为**处理。不同信号有不同的默认处理方式，例如：
   - `SIGKILL`会直接终止进程。
   - `SIGSTOP`会暂停进程，而`SIGCONT`会恢复进程的执行。

```plaintext
默认处理由`kernel/include/proc.h`当中的`handle_signal`实现，我们后面需要在`kernel/include/proc.c`中实现它。
```



1. **信号的递送**： 内核在进程恢复执行用户态代码之前，通过`do_signal()`函数检查`sigpending_queue`中的信号。如果有未被阻塞的信号，内核会调用信号处理函数执行相应操作。该过程通常会在上下文切换`（proc_run）`时发生。 `do_signal`和`proc_run`需要在后面修改。

**4. 信号的返回** 信号处理完成后，进程会继续执行被中断的代码。系统在调用信号处理函数时，保存了进程的执行上下文，因此信号处理完成后可以安全地返回到信号之前的状态。在真实的Linux系统中，大部分信号处理程序会在用户态完成（因为涉及到访问用户地址空间），所以在信号处理程序执行结束之后会通过`sigreturn`返回内核态做一些善后工作。我们在实验中可以省略这一步，因为在分页（[WEEK3]()）那里为了好操作我们把内核的地址都映射到每个用户进程的地址空间中，所以这一步的地址切换与相关的善后工作就都可以省略。

**5. 信号的特殊处理** 某些信号是不可被捕获或忽略的（如`SIGKILL`和`SIGSTOP`）。这类信号的处理逻辑通常直接由内核完成，进程无法改变它们的行为。在实验里，我们约定`SIGKILL`，`SIGSTOP`和`SIGCONT`三个信号的处理会立即处理，而不是挂载到`sigpending_queue`上之后等待上下文切换时处理。

**6. 信号的处理时机** 信号并不会立即被处理。信号的处理时机通常是当进程即将进入用户态或从中断返回时，通过`do_signal()`函数检查并递送。如果信号已经被阻塞，它们将会被保留在`sigpending_queue`，直到解除阻塞时才会处理。

![week8 2 fig1](https://git.nju.edu.cn/nju-se-oslab/oslab2025autumn/-/wikis/figures/week8/sigpipeline.png)

上图是Linux的信号检测与处理流程。在我们的Toy OS中，除了信号处理部分因为分页机制的简化不需要频繁切换页目录之外，其余部分是一样的。

### WEEK8 3 执行信号处理程序：`do_signal`

了解了信号机制的执行流程，我们现在就来自底向上地实现信号机制的处理。

就像上一节说的那样，在进程返回用户态之前，会调用`do_signal()`来执行信号处理程序。我们先来实现`do_signal`这个函数，你前面应该已经在`kernel/include/proc.h`声明了这个函数。

`do_signal`接收一个参数`proc_t *proc`，它会遍历`proc`这个控制块里面的`sigpending_queue`，找到一个可以处理的信号，然后调用它的信号处理函数(`proc->sigaction[...]`)，然后返回，因为`do_signal`每次只处理一个信号，有多的只能等下次再来处理。

听起来很简单（实际上也确实不难），但是仍旧有一些细节需要好好思考：

- 首先，`sigpending`是一个双端队列，也就是如果你去仔细看`list_t`的实现，会发现它实际上有`prev`和`next`两个指针，所以遍历这个链表不是简单地到`NULL`结束，你需要思考一下遍历条件怎么写才对，否则很容易出现死循环的错误。信号存储的方式是在`list_t.ptr`里面存一个整型数（强制转换一下类型就可以在`void *`里面存`int`了），把这个信号的编号`signo`取出来就可以进行后面的处理。
- 其次，什么样子的信号才是“可处理的”？由于信号阻塞情况的存在，有一些被接收到的信号会挂在`sigpending_queue`上面，但是这个时候不会处理它们。你需要通过`proc->sigblocked`判断某个信号是否被阻塞了。如果信号`signo`被阻塞了，那么`sigblocked`的第`signo`位比特就会是1
- 找到`signo`这个可以处理的信号之后，通过`proc->sigaction`调用对应的信号处理函数。
- 最后，记得用`list_remove`这个链表API删除掉已经处理过的信号。在遍历过程中删除节点，你需要小心处理。（不过因为后面会处理完一个之后`break`，所以这里好像问题也不大。）

写完`do_signal`之后，我们来实现信号的默认处理函数`handle_signal`：

```c
void handle_signal(int signo, proc_t *proc) {
  // WEEK8-signal
  assert(signo >= 0 && signo < SIGNAL_NUM);
  switch (signo) {
    case SIGSTOP:
      // Handle SIGHUP logic
      TODO();
      break;

    case SIGCONT:
      // TODO: Implement SIGCONT logic here
      TODO();
      break;

    case SIGKILL:
      // Handle SIGKILL signal
      TODO();
      break;

    case SIGUSR1:
      printf("Signal SIGUSR1 in proc %d is not defined.\n", proc_curr()->tgid);
      break;

    case SIGUSR2:
      printf("Signal SIGUSR2 in proc %d is not defined.\n", proc_curr()->tgid);
      break;

    default:
      printf("Received an invalid signal number: %d\n", signo);
      panic("Signal error");
      break;
  }
}
```



`handle_signal`的基本框架就是一个`switch-case`语句，针对不同的信号`signo`执行不同逻辑。`SIGUSR{1~3}`是用户定义信号，现在默认没有实现；`SIGSTOP`, `SIGCONT`, `SIGKILL`这三个系统信号有3个`TODO`需要大家补充，不过这三个分支我们留到`kill`系统调用的实现那里补充。现在大家把`handle_signal`这个框架复制到`kernel/src/proc.c`里就好了。

然后我们需要初始化控制块里面的`sigblocked`, `sigaction`以及`sigpending_queue`三个成员变量，需要在`kernel/src.proc.c`中的`init_proc`和`proc_alloc`当中初始化它们。其中`sigblocked`初始化为0，而对于`sigaction`当中的每个变量就初始化为`handle_signal`，调用默认信号处理逻辑。

此外，最好在`proc_free`和`thread_free`两个函数里面补上对信号机制相关变量的回收。

最后，来思考一下我们应该在什么地方调用`do_signal`。对于真实的Linux系统，在返回用户态之前，会调用`do_signal()`转向用户空间执行信号处理程序。在我们的实验中，系统会调用`irq_iret(ctx)`返回用户态，所以理论上我们在每次`irq_iret`之前调用`do_signal`处理信号机制就可以了。

在代码中有两处地方用到了`irq_iret`。一处是在`kernel/src/proc.c`的`proc_run()`里面，为了处理信号机制，你应当在`proc_run`里面加上`do_signal`。还有一处在`kernel/src/cte.c`的`irq_handle`最后：当中断处理结束之后，还能返回`irq_handle`函数的话，程序就会在最后通过`irq_return`返回用户态。但是，在这里`irq_handle`的`irq_iret`前面**不能**加上`do_signal`。原因在于用户自定义的信号程序可能会用到系统调用，比如在处理信号的时候`printf`点东西出来，那么这时候如果在`irq_handle`的`irq_iret`前面加上`do_signal`，程序会又陷入死循环的风险。（不信邪你可以在这里先加上看看。）

总结一下这一节的代码任务：

------

> **代码任务2**
>
> 1. 按要求在`kernel/src/proc.c`中补充`do_signal`函数。
> 2. 根据手册指示在`kernel/src/proc.c`里面加上`handle_signal`，不过暂时可以不用完全实现它
> 3. 在`kernel/src/proc.c`的`init_proc`和`proc_alloc`中加上对`sigblocked`, `sigaction`, `sigpending_queue`的初始化
> 4. 根据手册指示在合适的位置调用`do_signal`处理信号

### WEEK8 4 信号传递系统调用：`kill`

上一节我们实现了信号机制的底层实现函数`do_signal`，这一节我们就来实现上层的信号传递系统调用`kill`, 随便把`handle_signal`函数里面没有补全的部分补全了。

首先让我们在用户态加上信号相关的宏，这些宏和[第一节]()在`kernel/include/signal.h`中定义的宏是一样的：用户也要用到这些信号宏来发送信号。具体来讲，你需要在`lib/include/lib.h`加上下面这些宏：

```c
// WEEK8-signal
#define SIGNAL_NUM 6

#define SIGSTOP     0  // unblockable
#define SIGCONT     1  // unblockable
#define SIGKILL     2  // unblockable
#define SIGUSR1     3  // blockable, user-defined
#define SIGUSR2     4  // blockable, user-defined
#define SIGUSR3     5  // blockable, user-defined

#define SIG_BLOCK   0
#define SIG_UNBLOCK 1
#define SIG_SETMASK 2
```



上一周我们已经实现了一个`kill`系统调用，不过那时我们是望文生义把它定义成直接杀死对应的进程。这一周我们会把`kill`编程它的本来面貌：一个用来发送信号的系统调用。

因此，我们需要首先修改用户态文件中关于`kill`系统调用的声明与实现：

1. 在`user/include/ulib.h`中修改`kill`的声明，调整为：

```c
int kill(int pid, int signo);
```



相比之前，现在的`kill`系统调用额外接收一个信号参数`signo`。

1. 然后修改 `user/ulib/syscall.c`中`kill`系统调用的实现，具体改成这样（也就是多传递一个参数）：

```c
int kill(int pid, int signo) {
  return (int)syscall(SYS_kill, (size_t)pid, (size_t)signo, 0, 0, 0);
}
```



之后我们需要到内核态补充`kill`系统调用具体的实现：在`kernel/src/syscall.c`中修改`sys_kill`。（之前写得可以全注释掉，现在`sys_kill`的行为跟之前不一样了，不过之前写得代码后面还用得上，你可以先留着。）

修改`sys_kill`的第一步是增加`sys_kill`的参数：`int sys_kill(int pid, int signo)`。

`sys_kill`还是需要通过`pid2proc`，由参数`pid`得到对应的控制块指针。如果得到的指针是空指针，那么返回错误。（你可以返回`3`，和Linux中的`ESRCH`对齐，意思是`No such process`。）

你还需要检查参数`signo`的正确性：它需要在大于等于`0`并且小于`SIGNAL_NUM`。如果`signo`越界了，你可以返回`22`，与Linux中的`EINVAL`相同，意思是`Invalid signal`。

确保`pid`和`signo`两个参数都没问题之后，判断需要处理的信号是需要立即处理的`SIGSTOP, SIGCONT, SIGKILL`，还是可以缓一缓再看的`SIGUSR{1~3}`。

如果是前者，也就是`SIGSTOP, SIGCONT, SIGKILL`三者之一，那么直接调用对应进程的`sigaction[signo]`，用对应的处理函数处理。

如果是后者，也就是可以缓一缓再看的`SIGUSR{1~3}`，那么需要把这个信号挂到对应进程的`sigpending_queue`上。这时候你需要注意`sigpending_queue`上每种信号至多挂一个。也就是说假如`sigpending_queue`上已经有`SIGUSR1`了，再来一个`SIGUSR1`，这个就不用额外挂上去了。

没啥问题，记得给`sys_kill`返回`0`。

最后我们需要补全上一节没有补全的`handle_signal`函数：`SIGSTOP, SIGCONT, SIGKILL`三个信号的处理需要你补全。

`SIGSTOP`会让进程停止执行，也就是把进程的状态改成`BLOCKED`。如果被停止执行的进程恰好现在正在运行，则还需要通过`INT(0x81)`让出CPU。

`SIGCONT`就是让进程恢复执行，把状态修改成`READY`就可以了。

`SIGKILL`会杀死对应的进程，这就跟上一节实现的望文生义版`kill`一样了，你可以把上一节的代码挪到这里来用，具体手册请参考[这里]()关于`kill`的部分。

总结一下这一节的代码任务：

------

> **代码任务3**
>
> 1. 根据手册要求，在`lib/include/lib.h`中加上信号相关的信号宏；
> 2. 根据手册要求修改用户态`kill`系统调用的实现：
>
> - 在`user/include/ulib.h`中修改`kill`的声明，加上一个参数`signo`；
> - 在`user/ulib/syscall.c`中修改`kill`系统调用的实现
>
> 1. 按照手册要求在`kernel/src/syscall.c`中修改`sys_kill`的实现；
> 2. 在`kernel/src/proc.c`中补全`handle_signal`函数，完成`SIGSTOP, SIGCONT, SIGKILL`的处理逻辑。

------

完成这一节的试验任务之后，你应该可以顺利跑起来`killtest`和`sigtest1`这两个用例，示例输出如下：

```shell
Hello from OS!
$ killtest
Main process (PID: 2) starts running.
Process (PID: 3) is running and will try to kill itself...
Child process (PID: 5) waiting for kill...
Parent process (PID: 4) trying to kill child (PID: 5)
The child process (PID: 5) is killed
Child process (PID: 5) killed by signal
Main process (PID: 2) finished.
$ sigtest1
Main process (PID: 6) starts running.
Child process (PID: 7) is running...
Sent SIGSTOP to child (PID: 7).
Sent SIGCONT to child (PID: 7).
Child process (PID: 7) is exiting after running.
Child exited normally with status 0.
Main process (PID: 6) finished.
```

### WEEK8 5 信号处理相关的系统调用：`sigaction`和`sigprocmask`

`kill`是信号机制的灵魂系统调用，有了它我们就可以在进程/线程之间发送信号了。

但是再很多时候用户可能需要自定义独特的信号处理函数，比如可以利用`SIGUSR{1~3}`完成一些独特的需求，这时候就需要通过`sigaction`系统调用修改某个信号对应的处理逻辑。

此外，用户可能不希望相应某些信号，这时候需要将这些信号*堵塞*起来，这就需要用到`sigprocmask`这个系统调用来设置信号的堵塞情况。

这一节我们就来实现这两个系统调用。不过由于它们之前没有定义在代码框架里面，所以首先请你到`lib/include/sysnum.h`中，加上`SYS_sigaction`和`SYS_sigprocmask`两个与系统调用有关的宏。（顺着之前的宏往下编号就好了，不过记得修改总数。）

```c
// lib/include/sysnum.h
...
#define SYS_sigaction        42
#define SYS_sigprocmask      43

#define NR_SYS         44
```



首先让我们来实现`sigaction`这个系统调用，它的原型是：

```c
int sigaction(int signo, const void *act, void **oldact)
```



`sigaction`函数为指定信号设置处理函数，它的三个参数分别是：

1. `signo`：指出接收信号的类型，也就是要修改哪个信号的处理函数
2. `act`，参数形式是一个`void *`指针，但实际上这里应该传入一个函数指针，对应了修改后的信号处理函数地址
3. `oldact`，参数形式是一个指向`void *`指针的指针，我们把旧的处理函数地址存在`oldact`里面，如果他不是`NULL`的话。

你需要在`user/include/ulib.h`中增加`sigaction`的声明，并在`user/ulib/syscall.c`中增加`sigaction`系统调用的实现，这里跟上一节修改`kill`的逻辑是一样的，我就不再赘述了。

之后需要到`kernel/src/syscall.c`中补全这个系统调用的处理。第一步是在`kernel/src/syscall.c`中的`syscall_handle`数组中增加`[SYS_sigaction] = sys_sigaction`；再实现`sys_sigaction`函数：

```c
int sys_sigaction(int signo, const void *act, void **oldact){
  // WEEK8-signal: set new signal action handler
  TODO();
}
```



这个函数的功能在介绍参数的时候基本讲清楚了，这里就不再重复了。

第二个要实现的参数是`sigprocmask`，它的原型是：

```c
int sigprocmask(int how, const int set, int *oldset);
```



`sigprocmask`修改当前进程的信号屏蔽字（signal mask）的方法。信号屏蔽字决定了进程当前阻塞哪些信号。通过该函数，程序可以阻止某些信号的递送，或取消阻止之前屏蔽的信号。被阻塞的信号不会被递送给进程，而是在屏蔽解除后再处理。

它的三个函数分别是：

1. `how`：决定如何修改当前的信号屏蔽字，可以是以下三种操作（详见下文）。
2. `set`：指定需要操作的信号集合（由信号的位图表示，通常为整型数）。它指示要修改的信号。
3. `oldset`：如果不为 NULL，保存调用之前的信号屏蔽字。

`how`的取值有三种：`SIG_BLOCK`, `SIG_UNBLOCK`和`SIG_SETMASK`。你可以到之前实现的`lib/include/lib.h`中查看。它们的含义如下：

1. `SIG_BLOCK`：将`set`参数中指定的信号**添加**到当前的信号屏蔽字中，作用是阻塞 set 中列出的信号。这些信号会被加入到当前的屏蔽信号集中。
2. `SIG_UNBLOCK`：从当前的信号屏蔽字中移除`set`参数中指定的信号，作用是取消阻塞`set`中列出的信号。
3. `SIG_SETMASK`：用`set`参数中指定的信号集合替换当前的信号屏蔽字，作用是将当前屏蔽字设置为`set`中的信号集合，旧的屏蔽字会被完全替换。

和`sigaction`一样，你需要在`user/include/ulib.h`中增加`sigprocmask`的声明，并在`user/ulib/syscall.c`中增加`sigprocmask`系统调用的实现，这里不再赘述细节了。

之后需要到`kernel/src/syscall.c`中补全这个系统调用的处理。第一步是在`kernel/src/syscall.c`中的`syscall_handle`数组中增加`[SYS_sigprocmask] = sys_sigprocmask`；再实现`sys_sigprocmask`函数：

```c
int sys_sigprocmask(int how, const int set, int *oldset){
  // WEEK8-signal: set new signal action handler
  TODO();
}
```



怎样实现，前文描述已经够详细了，这里就不再赘述了。

------

> **代码任务4**
>
> 1. 到`lib/include/sysnum.h`中，加上`SYS_sigaction`和`SYS_sigprocmask`两个与系统调用有关的宏。
> 2. 实现`sigaction`系统调用：
>
> - 在`user/include/ulib.h`中增加`sigaction`的声明，并在`user/ulib/syscall.c`中增加`sigaction`系统调用的实现
> - 在`kernel/src/syscall.c`中实现`sys_sigaction`，并补全`syscall_handle`数组
>
> 1. 实现`sigprocmask`系统调用：
>
> - 在`user/include/ulib.h`中增加`sigprocmask`的声明，并在`user/ulib/syscall.c`中增加`sigprocmask`系统调用的实现
> - 在`kernel/src/syscall.c`中实现`sys_sigprocmask`，并补全`syscall_handle`数组

------

写完这一节的代码任务之后，可以测试`sigtest2`和`sigtest3`两个用例，示例输出如下：

```shell
Hello from OS!
$ sigtest2
sigaction begins.
sigaction test passed.
$ sigtest3
Multi-thread signal test begins.
handle sigusr1
handle sigusr2
handle sigusr1
handle sigusr2
handle sigusr1
handle sigusr2
handle sigusr1
handle sigusr2
handle sigusr1
handle sigusr2
Multi-thread signal test passed.
```