// Replaces the PSP SDK's recvmsg(), which ENet uses to receive every network
// message. The SDK's version (libcglue) receives the data but then reports
// 0 bytes, so ENet thinks nothing arrived and network play cannot connect.
// It is linked into the program itself so it is found before the SDK's.

#ifdef __PSP__

#include <errno.h>
#include <sys/socket.h>

ssize_t recvmsg(int s, struct msghdr *msg, int flags) {
    // ENet always receives into a single buffer.
    if(msg == NULL || msg->msg_iovlen != 1) {
        errno = EINVAL;
        return -1;
    }
    socklen_t *namelen = msg->msg_name ? &msg->msg_namelen : NULL;
    ssize_t ret = recvfrom(s, msg->msg_iov[0].iov_base, msg->msg_iov[0].iov_len, flags,
                           (struct sockaddr *)msg->msg_name, namelen);
    msg->msg_controllen = 0;
    msg->msg_flags = 0;
    return ret;
}

#endif // __PSP__
