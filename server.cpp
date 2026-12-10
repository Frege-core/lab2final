#include <arpa/inet.h>
#include <cerrno>
#include <cstring>
#include <iostream>
#include <string>
#include <vector>
#include <sys/socket.h>
#include <sys/time.h>
#include <unistd.h>

const int PORT = 5000;
const int TIMEOUT_SECONDS = 300;
const std::size_t MAX_MESSAGE_LENGTH = 512;
const std::size_t MAX_LINE_LENGTH = 1024;
const std::size_t MAX_HISTORY_SIZE = 100;

enum class ServerState {
    WAITING_FOR_REQUEST,
    PROCESSING_REQUEST,
    SENDING_RESPONSE,
    ERROR,
    CLOSING
};

struct HistoryEntry {
    std::size_t number;
    std::string text;
    std::string server_reply;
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
            std::cout << "Client closed the connection.\n";
            return false;
        }

        if (received < 0) {
            if (errno == EINTR) {
                continue;
            }
            if (errno == EAGAIN || errno == EWOULDBLOCK) {
                std::cerr << "Timeout: client did not send a complete message.\n";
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

std::string make_history_response(const std::vector<HistoryEntry>& history) {
    std::string response = "HISTORY_BEGIN\n";

    if (history.empty()) {
        response += "HISTORY_EMPTY\n";
    } else {
        for (const HistoryEntry& entry : history) {
            response += "HISTORY_LINE " + std::to_string(entry.number)
                        + ": Client: " + entry.text + "\n";
            response += "HISTORY_LINE " + std::to_string(entry.number)
                        + ": Server: " + entry.server_reply + "\n";
        }
    }

    response += "HISTORY_END\n";
    return response;
}

void handle_client(int client_socket,
                   std::vector<HistoryEntry>& history,
                   std::size_t& next_message_number) {
    ServerState state = ServerState::WAITING_FOR_REQUEST;
    std::string request;
    std::string response;
    std::string error_text;
    bool close_after_response = false;

    while (state != ServerState::CLOSING) {
        switch (state) {
            case ServerState::WAITING_FOR_REQUEST:
                std::cout << "Server state 1: waiting for a request.\n";
                if (!receive_line(client_socket, request)) {
                    state = ServerState::CLOSING;
                    break;
                }
                state = ServerState::PROCESSING_REQUEST;
                break;

            case ServerState::PROCESSING_REQUEST:
                if (request.rfind("MSG ", 0) == 0) {
                    std::string text = request.substr(4);

                    if (text.empty() || text.size() > MAX_MESSAGE_LENGTH) {
                        error_text = "Message must contain 1 to 512 bytes.";
                        state = ServerState::ERROR;
                        break;
                    }

                    std::string server_reply = "Message accepted.";
                    history.push_back({next_message_number, text, server_reply});
                    std::cout << "Accepted message #" << next_message_number
                              << ": " << text << '\n';
                    ++next_message_number;

                    if (history.size() > MAX_HISTORY_SIZE) {
                        history.erase(history.begin());
                    }

                    response = "ACK " + std::to_string(history.back().number)
                               + ": " + server_reply + " Your message: " + text + "\n";
                    state = ServerState::SENDING_RESPONSE;
                } else if (request == "HISTORY") {
                    response = make_history_response(history);
                    state = ServerState::SENDING_RESPONSE;
                } else if (request == "QUIT") {
                    response = "BYE\n";
                    close_after_response = true;
                    state = ServerState::SENDING_RESPONSE;
                } else {
                    error_text = "Unknown request. Use MSG, HISTORY or QUIT.";
                    state = ServerState::ERROR;
                }
                break;

            case ServerState::ERROR:
                std::cerr << "Server state ERROR: " << error_text << '\n';
                response = "ERROR " + error_text + "\n";
                state = ServerState::SENDING_RESPONSE;
                break;

            case ServerState::SENDING_RESPONSE:
                std::cout << "Server state 3: sending response.\n";
                if (!send_all(client_socket, response)) {
                    state = ServerState::CLOSING;
                    break;
                }

                response.clear();
                if (close_after_response) {
                    state = ServerState::CLOSING;
                } else {
                    state = ServerState::WAITING_FOR_REQUEST;
                }
                break;

            case ServerState::CLOSING:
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

    std::vector<HistoryEntry> history;
    std::size_t next_message_number = 1;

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
            handle_client(client_socket, history, next_message_number);
        }

        close(client_socket);
        std::cout << "Client connection closed. Waiting for another client.\n";
    }

    close(server_socket);
    return 1;
}
