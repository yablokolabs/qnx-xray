/* Fixture: two processes MsgSend() to each other; neither ever receives. */
#include <stdio.h>
#include <stdlib.h>
#include <sys/neutrino.h>
#include <unistd.h>

int main(int argc, char **argv) {
    unsigned seconds = argc > 1 ? (unsigned)atoi(argv[1]) : 60;
    int fds[2];
    int my_chid = ChannelCreate(0);
    if (my_chid == -1 || pipe(fds) == -1) { perror("setup"); return 1; }

    pid_t child = fork();
    if (child == -1) { perror("fork"); return 1; }
    alarm(seconds);
    char msg[16] = "ping", reply[16];

    if (child == 0) {
        int child_chid = ChannelCreate(0);
        int coid = ConnectAttach(0, getppid(), my_chid, _NTO_SIDE_CHANNEL, 0);
        if (child_chid == -1 || coid == -1) { perror("child setup"); return 1; }
        if (write(fds[1], &child_chid, sizeof child_chid) != sizeof child_chid) return 1;
        MsgSend(coid, msg, sizeof msg, reply, sizeof reply); /* parent never receives */
        return 0;
    }

    int child_chid;
    if (read(fds[0], &child_chid, sizeof child_chid) != sizeof child_chid) return 1;
    int coid = ConnectAttach(0, child, child_chid, _NTO_SIDE_CHANNEL, 0);
    if (coid == -1) { perror("ConnectAttach"); return 1; }
    printf("READY sendcycle pids=%d,%d\n", getpid(), child);
    fflush(stdout);
    MsgSend(coid, msg, sizeof msg, reply, sizeof reply); /* child never receives */
    return 0;
}
