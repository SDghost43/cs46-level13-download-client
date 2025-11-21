// download.c - Level 13 File Download Client
// System Programming in C (CSCI 46)
// NOTE: Written to be reasonably clear, not ultra-fancy.

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <sys/types.h>
#include <sys/socket.h>
#include <netdb.h>
#include <errno.h>
#include <ctype.h>
#include <sys/stat.h>
#include <time.h>

#define BUF_SIZE 4096
#define MAX_FILES 256

struct FileInfo {
    char name[256];
    long size;
};

static void trim_newline(char *s) {
    if (!s) return;
    size_t len = strlen(s);
    if (len > 0 && (s[len - 1] == '\n' || s[len - 1] == '\r')) {
        s[len - 1] = '\0';
    }
}

// Read a single line (ending in '\n') from the socket.
ssize_t read_line(int sockfd, char *buf, size_t maxlen) {
    size_t i = 0;
    while (i < maxlen - 1) {
        char c;
        ssize_t n = recv(sockfd, &c, 1, 0);
        if (n <= 0) {
            if (n == 0 && i == 0) {
                return 0; // connection closed and no data
            }
            break;
        }
        buf[i++] = c;
        if (c == '\n') {
            break;
        }
    }
    buf[i] = '\0';
    return (ssize_t)i;
}

// Send a command string plus newline.
int send_command(int sockfd, const char *cmd) {
    char line[512];
    snprintf(line, sizeof(line), "%s\n", cmd);
    size_t len = strlen(line);
    ssize_t n = send(sockfd, line, len, 0);
    if (n < 0 || (size_t)n != len) {
        perror("send");
        return -1;
    }
    return 0;
}

// Expect a line that starts with +OK or -ERR.
// Returns 0 on +OK, -1 on -ERR.
int read_status_line(int sockfd, char *line, size_t len) {
    if (read_line(sockfd, line, len) <= 0) {
        fprintf(stderr, "Error: failed to read status line from server.\n");
        return -1;
    }
    // We don't show raw status to the user.
    if (strncmp(line, "+OK", 3) == 0) {
        return 0;
    } else if (strncmp(line, "-ERR", 4) == 0) {
        return -1;
    } else {
        fprintf(stderr, "Unexpected status from server: %s", line);
        return -1;
    }
}

// Connect to host:port, return socket fd or -1 on error.
int connect_to_server(const char *hostname, const char *port) {
    struct addrinfo hints;
    struct addrinfo *res, *rp;
    int sockfd = -1;
    int rv;

    memset(&hints, 0, sizeof(hints));
    hints.ai_family = AF_UNSPEC;     // IPv4 or IPv6
    hints.ai_socktype = SOCK_STREAM; // TCP

    if ((rv = getaddrinfo(hostname, port, &hints, &res)) != 0) {
        fprintf(stderr, "getaddrinfo: %s\n", gai_strerror(rv));
        return -1;
    }

    for (rp = res; rp != NULL; rp = rp->ai_next) {
        sockfd = socket(rp->ai_family, rp->ai_socktype, rp->ai_protocol);
        if (sockfd == -1) continue;

        if (connect(sockfd, rp->ai_addr, rp->ai_addrlen) == 0) {
            break; // success
        }

        close(sockfd);
        sockfd = -1;
    }

    freeaddrinfo(res);

    if (sockfd == -1) {
        fprintf(stderr, "Could not connect to %s:%s\n", hostname, port);
    }

    return sockfd;
}

// Ask before overwriting an existing file.
int should_overwrite(const char *filename) {
    struct stat st;
    if (stat(filename, &st) != 0) {
        // File does not exist, safe to write.
        return 1;
    }
    printf("File \"%s\" already exists. Overwrite? (y/n): ", filename);
    char ans[16];
    if (!fgets(ans, sizeof(ans), stdin)) {
        return 0;
    }
    if (ans[0] == 'y' || ans[0] == 'Y') {
        return 1;
    }
    return 0;
}

// Ask SIZE and parse it into a long.
long get_file_size(int sockfd, const char *filename) {
    char cmd[512];
    char line[512];

    snprintf(cmd, sizeof(cmd), "SIZE %s", filename);
    if (send_command(sockfd, cmd) < 0) {
        return -1;
    }
    if (read_status_line(sockfd, line, sizeof(line)) != 0) {
        // -ERR line likely; we can read the error message too.
        if (read_line(sockfd, line, sizeof(line)) > 0) {
            fprintf(stderr, "Server error: %s", line);
        }
        return -1;
    }
    // For SIZE, the +OK line also contains the size, e.g. "+OK 4935"
    long size = -1;
    if (sscanf(line, "+OK %ld", &size) != 1) {
        fprintf(stderr, "Could not parse file size from: %s", line);
        return -1;
    }
    return size;
}

// Download a single file.
int download_file(int sockfd, const char *filename) {
    char cmd[512];
    char line[512];

    long filesize = get_file_size(sockfd, filename);
    if (filesize < 0) {
        fprintf(stderr, "Could not get size for \"%s\".\n", filename);
        return -1;
    }

    if (!should_overwrite(filename)) {
        printf("Skipping \"%s\".\n", filename);
        // We still need to consume a GET response if we sent it,
        // but we haven't yet, so just return.
        return 0;
    }

    snprintf(cmd, sizeof(cmd), "GET %s", filename);
    if (send_command(sockfd, cmd) < 0) {
        return -1;
    }

    // Expect +OK or -ERR.
    if (read_status_line(sockfd, line, sizeof(line)) != 0) {
        // read error message line and show it in a friendly way
        if (read_line(sockfd, line, sizeof(line)) > 0) {
            trim_newline(line);
            printf("Server error: %s\n", line);
        } else {
            printf("Error downloading \"%s\".\n", filename);
        }
        return -1;
    }

    FILE *fp = fopen(filename, "wb");
    if (!fp) {
        perror("fopen");
        // We should still read and discard filesize bytes from socket
        // to keep protocol in sync.
        long remaining = filesize;
        char tmpbuf[BUF_SIZE];
        while (remaining > 0) {
            ssize_t to_read = remaining < BUF_SIZE ? remaining : BUF_SIZE;
            ssize_t n = recv(sockfd, tmpbuf, to_read, 0);
            if (n <= 0) break;
            remaining -= n;
        }
        return -1;
    }

    printf("Downloading \"%s\" (%ld bytes)...\n", filename, filesize);

    long remaining = filesize;
    char buf[BUF_SIZE];

    while (remaining > 0) {
        ssize_t to_read = remaining < BUF_SIZE ? remaining : BUF_SIZE;
        ssize_t n = recv(sockfd, buf, to_read, 0);
        if (n <= 0) {
            fprintf(stderr, "Connection lost while downloading \"%s\".\n", filename);
            fclose(fp);
            return -1;
        }
        fwrite(buf, 1, (size_t)n, fp);
        remaining -= n;
    }

    fclose(fp);
    printf("Done downloading \"%s\".\n", filename);
    return 0;
}

// Get the file listing and store it in array. Also print nicely.
int get_file_list(int sockfd, struct FileInfo files[], int *count) {
    char line[512];

    if (send_command(sockfd, "LIST") < 0) {
        return -1;
    }
    if (read_status_line(sockfd, line, sizeof(line)) != 0) {
        if (read_line(sockfd, line, sizeof(line)) > 0) {
            trim_newline(line);
            printf("Server error: %s\n", line);
        }
        return -1;
    }

    printf("\nAvailable files:\n");
    printf("%-10s %-40s\n", "Size(B)", "Filename");
    printf("--------------------------------------------------------------\n");

    int idx = 0;
    while (1) {
        if (read_line(sockfd, line, sizeof(line)) <= 0) {
            fprintf(stderr, "Error reading file list.\n");
            return -1;
        }
        if (strcmp(line, ".\n") == 0 || strcmp(line, ".\r\n") == 0) {
            break;
        }

        long size = 0;
        char name[256];
        if (sscanf(line, "%ld %255s", &size, name) == 2) {
            printf("%-10ld %-40s\n", size, name);
            if (idx < MAX_FILES) {
                files[idx].size = size;
                strncpy(files[idx].name, name, sizeof(files[idx].name) - 1);
                files[idx].name[sizeof(files[idx].name) - 1] = '\0';
                idx++;
            }
        } else {
            // If parsing fails, just ignore that line for safety.
        }
    }

    *count = idx;
    if (idx == 0) {
        printf("(No files listed.)\n");
    }
    printf("\n");
    return 0;
}

void print_menu(void) {
    printf("Menu:\n");
    printf("  1) List available files\n");
    printf("  2) Download a file\n");
    printf("  3) Download ALL files (extra feature)\n");
    printf("  4) Quit\n");
    printf("Enter choice: ");
}

int main(void) {
    char host_choice[16];
    const char *hostname = NULL;
    const char *port = "3456";
    int sockfd;
    char line[512];

    printf("Which server do you want to connect to?\n");
    printf("  1) richmond.cs.sierracollege.edu\n");
    printf("  2) london.cs.sierracollege.edu\n");
    printf("Enter 1 or 2: ");

    if (!fgets(host_choice, sizeof(host_choice), stdin)) {
        fprintf(stderr, "No input.\n");
        return 1;
    }

    if (host_choice[0] == '1') {
        hostname = "richmond.cs.sierracollege.edu";
    } else if (host_choice[0] == '2') {
        hostname = "london.cs.sierracollege.edu";
    } else {
        printf("Invalid choice.\n");
        return 1;
    }

    printf("Connecting to %s:%s...\n", hostname, port);
    sockfd = connect_to_server(hostname, port);
    if (sockfd < 0) {
        return 1;
    }

    // Read initial +OK Greetings line.
    if (read_line(sockfd, line, sizeof(line)) <= 0) {
        fprintf(stderr, "Failed to read greeting from server.\n");
        close(sockfd);
        return 1;
    }
    // We don't show raw +OK Greetings to user, but you could log it:
    // printf("Server: %s", line);

    int running = 1;
    while (running) {
        print_menu();

        char buf[32];
        if (!fgets(buf, sizeof(buf), stdin)) {
            break;
        }
        int choice = atoi(buf);

        if (choice == 1) {
            struct FileInfo files[MAX_FILES];
            int count = 0;
            get_file_list(sockfd, files, &count);
        } else if (choice == 2) {
            char filename[256];
            printf("Enter filename to download: ");
            if (!fgets(filename, sizeof(filename), stdin)) {
                continue;
            }
            trim_newline(filename);
            if (filename[0] == '\0') {
                printf("No filename entered.\n");
                continue;
            }
            download_file(sockfd, filename);
        } else if (choice == 3) {
            // Download ALL files (extra feature).
            struct FileInfo files[MAX_FILES];
            int count = 0;
            if (get_file_list(sockfd, files, &count) == 0) {
                for (int i = 0; i < count; i++) {
                    download_file(sockfd, files[i].name);
                }
            }
        } else if (choice == 4) {
            // Quit
            if (send_command(sockfd, "QUIT") == 0) {
                // Server should reply +OK and then close.
                if (read_line(sockfd, line, sizeof(line)) > 0) {
                    // ignore content
                }
            }
            running = 0;
        } else {
            printf("Invalid choice. Please enter a number 1–4.\n");
        }
    }

    close(sockfd);
    printf("Goodbye.\n");
    return 0;
}
