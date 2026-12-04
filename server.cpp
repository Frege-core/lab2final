#include <arpa/inet.h>
#include <cerrno>
#include <cstring>
#include <iostream>
#include <string>
#include <sys/socket.h>
#include <sys/time.h>
#include <unistd.h>

const int PORT = 5000;
const int TIMEOUT_SECONDS = 10;
const std::size_t MAX_MESSAGE_LENGTH = 128;

enum class ServerState {
    WAITING_FOR_REQUEST,
    PROCESSING_REQUEST,
    SENDING_RESPONSE,
    ERROR
};

bool set_socket_timeout(int socket_fd) {
    timeval timeout{};
    timeout.tv_sec = TIMEOUT_SECONDS;
    timeout.tv_usec = 0;

    if (setsockopt(socket_fd, SOL_SOCKET, SO_RCVTIMEO,
                   &timeout, sizeof(timeout)) < 0) {
        std::cerr << "Cannot set receive timeout: " << std::strerror(errno) << '\n';
        return false;
    }

    if (setsockopt(socket_fd, SOL_SOCKET, SO_SNDTIMEO,
                   &timeout, sizeof(timeout)) < 0) {
        std::cerr << "Cannot set send timeout: " << std::strerror(errno) << '\n';
        return false;
    }

    return true;
}

bool send_all(int socket_fd, const std::string& message) {
    std::size_t total_sent = 0;

    while (total_sent < message.size()) {
        ssize_t sent = send(socket_fd,
                            message.c_str() + total_sent,
                            message.size() - total_sent,
                            MSG_NOSIGNAL);

        if (sent < 0) {
            if (errno == EINTR) {
                continue;
            }
            std::cerr << "send error: " << std::strerror(errno) << '\n';
            return false;
        }

        if (sent == 0) {
            std::cerr << "Connection was closed while sending data.\n";
            return false;
        }

        total_sent += static_cast<std::size_t>(sent);
    }

    return true;
}

bool receive_line(int socket_fd, std::string& message) {
    message.clear();

    while (true) {
        char symbol;
        ssize_t received = recv(socket_fd, &symbol, 1, 0);

        if (received == 0) {
            std::cout << "Client closed the connection.\n";
            return false;
        }

        if (received < 0) {
            if (errno == EINTR) {
                continue;
            }
            if (errno == EAGAIN || errno == EWOULDBLOCK) {
                std::cerr << "Timeout: no message received in time.\n";
            } else {
                std::cerr << "recv error: " << std::strerror(errno) << '\n';
            }
            return false;
        }

        if (symbol == '\n') {
            return true;
        }

        if (message.size() >= MAX_MESSAGE_LENGTH) {
            std::cerr << "Error: incoming message is too long.\n";
            return false;
        }

        message += symbol;
    }
}

void handle_client(int client_socket) {
    ServerState state = ServerState::WAITING_FOR_REQUEST;
    std::string request;

    while (true) {
        switch (state) {
            case ServerState::WAITING_FOR_REQUEST:
                std::cout << "Server state 1: waiting for a request.\n";
                if (!receive_line(client_socket, request)) {
                    return;
                }

                if (request == "PING") {
                    state = ServerState::PROCESSING_REQUEST;
                } else {
                    state = ServerState::ERROR;
                }
                break;

            case ServerState::PROCESSING_REQUEST:
                std::cout << "Server state 2.1: PING received and accepted.\n";
                state = ServerState::SENDING_RESPONSE;
                break;

            case ServerState::SENDING_RESPONSE:
                std::cout << "Server state 3: sending PONG.\n";
                if (!send_all(client_socket, "PONG\n")) {
                    return;
                }
                state = ServerState::WAITING_FOR_REQUEST;
                break;

            case ServerState::ERROR:
                std::cerr << "Server state 2.2: unknown request: " << request << '\n';
                if (!send_all(client_socket, "ERROR\n")) {
                    return;
                }
                state = ServerState::WAITING_FOR_REQUEST;
                break;
        }
    }
}

int main() {
    std::cout << std::unitbuf;

    int server_socket = socket(AF_INET, SOCK_STREAM, 0);
    if (server_socket < 0) {
        std::cerr << "socket error: " << std::strerror(errno) << '\n';
        return 1;
    }

    int reuse_address = 1;
    if (setsockopt(server_socket, SOL_SOCKET, SO_REUSEADDR,
                   &reuse_address, sizeof(reuse_address)) < 0) {
        std::cerr << "setsockopt error: " << std::strerror(errno) << '\n';
        close(server_socket);
        return 1;
    }

    sockaddr_in server_address{};
    server_address.sin_family = AF_INET;
    server_address.sin_addr.s_addr = htonl(INADDR_ANY);
    server_address.sin_port = htons(PORT);

    if (bind(server_socket,
             reinterpret_cast<sockaddr*>(&server_address),
             sizeof(server_address)) < 0) {
        std::cerr << "bind error: " << std::strerror(errno) << '\n';
        close(server_socket);
        return 1;
    }

    if (listen(server_socket, 5) < 0) {
        std::cerr << "listen error: " << std::strerror(errno) << '\n';
        close(server_socket);
        return 1;
    }

    std::cout << "Server is listening on port " << PORT << ".\n";
    std::cout << "Waiting for a client. Press Ctrl+C to stop.\n";

    while (true) {
        sockaddr_in client_address{};
        socklen_t client_address_length = sizeof(client_address);

        int client_socket = accept(
            server_socket,
            reinterpret_cast<sockaddr*>(&client_address),
            &client_address_length
        );

        if (client_socket < 0) {
            if (errno == EINTR) {
                continue;
            }
            std::cerr << "accept error: " << std::strerror(errno) << '\n';
            break;
        }

        char client_ip[INET_ADDRSTRLEN] = {};
        inet_ntop(AF_INET, &client_address.sin_addr,
                  client_ip, sizeof(client_ip));
        std::cout << "Client connected: " << client_ip << '\n';

        if (set_socket_timeout(client_socket)) {
            handle_client(client_socket);
        }

        close(client_socket);
        std::cout << "Client connection closed. Waiting for another client.\n";
    }

    close(server_socket);
    return 0;
}
