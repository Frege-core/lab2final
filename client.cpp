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

enum class ClientState {
    SENDING_PING,
    WAITING_FOR_PONG,
    RESPONSE_RECEIVED,
    CHECKING_RESPONSE,
    FINISHED,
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
            std::cerr << "Server closed the connection.\n";
            return false;
        }

        if (received < 0) {
            if (errno == EINTR) {
                continue;
            }
            if (errno == EAGAIN || errno == EWOULDBLOCK) {
                std::cerr << "Timeout: no response received in time.\n";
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

int main(int argc, char* argv[]) {
    std::string server_ip = "127.0.0.1";
    int ping_count = 5;

    if (argc > 3) {
        std::cerr << "Usage: ./client [server_ip] [number_of_pings]\n";
        return 1;
    }

    if (argc >= 2) {
        server_ip = argv[1];
    }

    if (argc == 3) {
        try {
            ping_count = std::stoi(argv[2]);
        } catch (const std::exception&) {
            std::cerr << "Error: number_of_pings must be an integer.\n";
            return 1;
        }
    }

    if (ping_count < 1 || ping_count > 1000) {
        std::cerr << "Error: number_of_pings must be from 1 to 1000.\n";
        return 1;
    }

    int client_socket = socket(AF_INET, SOCK_STREAM, 0);
    if (client_socket < 0) {
        std::cerr << "socket error: " << std::strerror(errno) << '\n';
        return 1;
    }

    sockaddr_in server_address{};
    server_address.sin_family = AF_INET;
    server_address.sin_port = htons(PORT);

    int address_result = inet_pton(AF_INET, server_ip.c_str(),
                                   &server_address.sin_addr);
    if (address_result != 1) {
        std::cerr << "Error: invalid IPv4 address: " << server_ip << '\n';
        close(client_socket);
        return 1;
    }

    std::cout << "Connecting to " << server_ip << ':' << PORT << "...\n";

    if (connect(client_socket,
                reinterpret_cast<sockaddr*>(&server_address),
                sizeof(server_address)) < 0) {
        std::cerr << "connect error: " << std::strerror(errno) << '\n';
        close(client_socket);
        return 1;
    }

    if (!set_socket_timeout(client_socket)) {
        close(client_socket);
        return 1;
    }

    std::cout << "Connected. Sending " << ping_count << " PING message(s).\n";

    bool all_messages_ok = true;

    for (int i = 1; i <= ping_count; ++i) {
        std::cout << "\nExchange " << i << " of " << ping_count << ":\n";

        ClientState state = ClientState::SENDING_PING;
        std::string response;

        while (state != ClientState::FINISHED && state != ClientState::ERROR) {
            switch (state) {
                case ClientState::SENDING_PING:
                    std::cout << "Client state 1: sending PING.\n";
                    if (send_all(client_socket, "PING\n")) {
                        state = ClientState::WAITING_FOR_PONG;
                    } else {
                        state = ClientState::ERROR;
                    }
                    break;

                case ClientState::WAITING_FOR_PONG:
                    std::cout << "Client state 2: waiting for PONG.\n";
                    if (receive_line(client_socket, response)) {
                        state = ClientState::RESPONSE_RECEIVED;
                    } else {
                        state = ClientState::ERROR;
                    }
                    break;

                case ClientState::RESPONSE_RECEIVED:
                    std::cout << "Client state 3: response received: "
                              << response << '\n';
                    state = ClientState::CHECKING_RESPONSE;
                    break;

                case ClientState::CHECKING_RESPONSE:
                    if (response == "PONG") {
                        std::cout << "Client state 4: response is correct.\n";
                        state = ClientState::FINISHED;
                    } else {
                        std::cerr << "Error: expected PONG, received: "
                                  << response << '\n';
                        state = ClientState::ERROR;
                    }
                    break;

                case ClientState::FINISHED:
                case ClientState::ERROR:
                    break;
            }
        }

        if (state == ClientState::ERROR) {
            all_messages_ok = false;
            break;
        }
    }

    close(client_socket);

    if (!all_messages_ok) {
        std::cerr << "Client finished with an error.\n";
        return 1;
    }

    std::cout << "\nSuccess: all PING/PONG exchanges completed.\n";
    return 0;
}
