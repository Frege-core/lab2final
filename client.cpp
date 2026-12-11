#include <arpa/inet.h>
#include <cerrno>
#include <cstring>
#include <iostream>
#include <string>
#include <sys/socket.h>
#include <sys/time.h>
#include <unistd.h>

const int DEFAULT_PORT = 5000;
const int TIMEOUT_SECONDS = 30;
const std::size_t MAX_MESSAGE_LENGTH = 512;
const std::size_t MAX_LINE_LENGTH = 1024;

enum class ClientState {
    WAITING_FOR_INPUT,
    SENDING_REQUEST,
    WAITING_FOR_RESPONSE,
    PROCESSING_RESPONSE,
    RECEIVING_HISTORY,
    ERROR,
    FINISHED
};

enum class RequestType {
    MESSAGE,
    HISTORY,
    QUIT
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

bool send_all(int socket_fd, const std::string& data) {
    std::size_t total_sent = 0;

    while (total_sent < data.size()) {
        ssize_t sent = send(socket_fd,
                            data.data() + total_sent,
                            data.size() - total_sent,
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
                std::cerr << "Timeout: server did not send a complete response.\n";
            } else {
                std::cerr << "recv error: " << std::strerror(errno) << '\n';
            }
            return false;
        }

        if (symbol == '\n') {
            if (!message.empty() && message.back() == '\r') {
                message.pop_back();
            }
            return true;
        }

        if (message.size() >= MAX_LINE_LENGTH) {
            std::cerr << "Error: incoming line is too long.\n";
            return false;
        }

        message += symbol;
    }
}

int main(int argc, char* argv[]) {
    std::string server_ip = "127.0.0.1";

    if (argc > 2) {
        std::cerr << "Usage: ./client [server_ip]\n";
        return 1;
    }

    if (argc == 2) {
        server_ip = argv[1];
    }

    int client_socket = socket(AF_INET, SOCK_STREAM, 0);
    if (client_socket < 0) {
        std::cerr << "socket error: " << std::strerror(errno) << '\n';
        return 1;
    }

    if (!set_socket_timeout(client_socket)) {
        close(client_socket);
        return 1;
    }

    sockaddr_in server_address{};
    server_address.sin_family = AF_INET;
    server_address.sin_port = htons(DEFAULT_PORT);

    if (inet_pton(AF_INET, server_ip.c_str(), &server_address.sin_addr) != 1) {
        std::cerr << "Error: invalid IPv4 address.\n";
        close(client_socket);
        return 1;
    }

    if (connect(client_socket,
                reinterpret_cast<sockaddr*>(&server_address),
                sizeof(server_address)) < 0) {
        std::cerr << "connect error: " << std::strerror(errno) << '\n';
        close(client_socket);
        return 1;
    }

    std::cout << "Connected to " << server_ip << ':' << DEFAULT_PORT << ".\n";
    std::cout << "Enter a message and press Enter.\n";
    std::cout << "Commands: /history - show chat history, /quit - exit.\n\n";

    ClientState state = ClientState::WAITING_FOR_INPUT;
    RequestType request_type = RequestType::MESSAGE;
    std::string user_input;
    std::string request;
    std::string response;

    while (state != ClientState::FINISHED && state != ClientState::ERROR) {
        switch (state) {
            case ClientState::WAITING_FOR_INPUT:
                std::cout << "You: ";
                if (!std::getline(std::cin, user_input)) {
                    request_type = RequestType::QUIT;
                    request = "QUIT\n";
                    state = ClientState::SENDING_REQUEST;
                    break;
                }

                if (user_input == "/quit") {
                    request_type = RequestType::QUIT;
                    request = "QUIT\n";
                    state = ClientState::SENDING_REQUEST;
                } else if (user_input == "/history") {
                    request_type = RequestType::HISTORY;
                    request = "HISTORY\n";
                    state = ClientState::SENDING_REQUEST;
                } else if (user_input.empty()) {
                    break;
                } else if (user_input.size() > MAX_MESSAGE_LENGTH) {
                    std::cout << "Message is too long. Maximum is 512 bytes.\n";
                } else {
                    request_type = RequestType::MESSAGE;
                    request = "MSG " + user_input + "\n";
                    state = ClientState::SENDING_REQUEST;
                }
                break;

            case ClientState::SENDING_REQUEST:
                std::cout << "Client state 2: sending request.\n";
                if (!send_all(client_socket, request)) {
                    state = ClientState::ERROR;
                } else {
                    state = ClientState::WAITING_FOR_RESPONSE;
                }
                break;

            case ClientState::WAITING_FOR_RESPONSE:
                std::cout << "Client state 3: waiting for server response.\n";
                if (!receive_line(client_socket, response)) {
                    state = ClientState::ERROR;
                } else {
                    state = ClientState::PROCESSING_RESPONSE;
                }
                break;

            case ClientState::PROCESSING_RESPONSE:
                std::cout << "Client state 4: processing response.\n";
                if (request_type == RequestType::MESSAGE) {
                    if (response.rfind("ACK ", 0) == 0) {
                        std::cout << "Server: " << response.substr(4) << "\n\n";
                        state = ClientState::WAITING_FOR_INPUT;
                    } else if (response.rfind("ERROR ", 0) == 0) {
                        std::cout << "Server rejected the request: "
                                  << response.substr(6) << "\n\n";
                        state = ClientState::WAITING_FOR_INPUT;
                    } else {
                        std::cerr << "Unexpected response from server: "
                                  << response << '\n';
                        state = ClientState::ERROR;
                    }
                } else if (request_type == RequestType::HISTORY) {
                    if (response == "HISTORY_BEGIN") {
                        std::cout << "----- Chat history -----\n";
                        std::cout << "Client state 5: receiving history.\n";
                        state = ClientState::RECEIVING_HISTORY;
                    } else {
                        std::cerr << "Unexpected history response: " << response << '\n';
                        state = ClientState::ERROR;
                    }
                } else {
                    if (response == "BYE") {
                        std::cout << "Disconnected from server.\n";
                        state = ClientState::FINISHED;
                    } else {
                        std::cerr << "Unexpected response to QUIT: " << response << '\n';
                        state = ClientState::ERROR;
                    }
                }
                break;

            case ClientState::RECEIVING_HISTORY:
                if (!receive_line(client_socket, response)) {
                    state = ClientState::ERROR;
                    break;
                }

                if (response == "HISTORY_END") {
                    std::cout << "----- End of history -----\n\n";
                    state = ClientState::WAITING_FOR_INPUT;
                } else if (response == "HISTORY_EMPTY") {
                    std::cout << "History is empty.\n";
                } else if (response.rfind("HISTORY_LINE ", 0) == 0) {
                    std::cout << response.substr(13) << '\n';
                } else {
                    std::cerr << "Unexpected history line: " << response << '\n';
                    state = ClientState::ERROR;
                }
                break;

            case ClientState::ERROR:
            case ClientState::FINISHED:
                break;
        }
    }

    close(client_socket);
    return state == ClientState::ERROR ? 1 : 0;
}
