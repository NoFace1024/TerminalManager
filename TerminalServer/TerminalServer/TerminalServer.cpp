#define _WINSOCK_DEPRECATED_NO_WARNINGS

#include <iostream>
#include <string>
#include <vector>
#include <mutex>
#include <thread>
#include <atomic>
#include <sstream>
#include <ctime>
#include <chrono>
#include <memory>
#include <condition_variable>
#include <fstream>

#include <winsock2.h>
#include <ws2tcpip.h>

#pragma comment(lib, "ws2_32.lib")

using namespace std;

struct ClientSession
{
    int id;
    SOCKET socket;
    string hostName;
    string ip;
    bool online;
    time_t connectTime;
    time_t lastHeartbeat;

    string lastResponse;
    bool hasResponse;

    mutex mtx;
    condition_variable cv;
};

vector<shared_ptr<ClientSession>> clients;
mutex clientsMutex;
mutex logMutex;

atomic<int> nextClientId(1);
atomic<bool> running(true);

bool sendAll(SOCKET s, const char* data, int len)
{
    int total = 0;

    while (total < len)
    {
        int sent = send(s, data + total, len - total, 0);

        if (sent <= 0)
        {
            return false;
        }

        total += sent;
    }

    return true;
}

bool recvAll(SOCKET s, char* data, int len)
{
    int total = 0;

    while (total < len)
    {
        int received = recv(s, data + total, len - total, 0);

        if (received <= 0)
        {
            return false;
        }

        total += received;
    }

    return true;
}

bool sendMessage(SOCKET s, const string& msg)
{
    unsigned int len = htonl((unsigned int)msg.size());

    if (!sendAll(s, (char*)&len, sizeof(len)))
    {
        return false;
    }

    if (!msg.empty())
    {
        if (!sendAll(s, msg.c_str(), (int)msg.size()))
        {
            return false;
        }
    }

    return true;
}

bool recvMessage(SOCKET s, string& msg)
{
    unsigned int lenNet = 0;

    if (!recvAll(s, (char*)&lenNet, sizeof(lenNet)))
    {
        return false;
    }

    unsigned int len = ntohl(lenNet);

    if (len > 10 * 1024 * 1024)
    {
        return false;
    }

    msg.resize(len);

    if (len > 0)
    {
        if (!recvAll(s, &msg[0], len))
        {
            return false;
        }
    }

    return true;
}

string formatTime(time_t t)
{
    if (t == 0)
    {
        return "无";
    }

    tm localTime;
    localtime_s(&localTime, &t);

    char buffer[64];
    strftime(buffer, sizeof(buffer), "%Y-%m-%d %H:%M:%S", &localTime);

    return string(buffer);
}

void writeLog(const string& content)
{
    lock_guard<mutex> lock(logMutex);

    ofstream fout("server.log", ios::app);

    if (!fout.is_open())
    {
        return;
    }

    fout << "[" << formatTime(time(nullptr)) << "] " << content << endl;

    fout.close();
}

void showLogFile()
{
    ifstream fin("server.log");

    if (!fin.is_open())
    {
        cout << "暂无日志文件" << endl;
        return;
    }

    cout << endl;
    cout << "================ 服务端日志 ================" << endl;

    string line;

    while (getline(fin, line))
    {
        cout << line << endl;
    }

    fin.close();
}

string getHostNameFromRegisterMsg(const string& msg)
{
    string prefix = "REGISTER|";

    if (msg.rfind(prefix, 0) == 0)
    {
        return msg.substr(prefix.length());
    }

    return "Unknown";
}

void markClientOffline(shared_ptr<ClientSession> client, const string& reason)
{
    unique_lock<mutex> lock(client->mtx);

    if (!client->online)
    {
        return;
    }

    client->online = false;
    closesocket(client->socket);
    client->cv.notify_all();

    cout << endl;
    cout << "客户端 ID " << client->id << " 已离线，原因：" << reason << endl;
    writeLog(
        "客户端离线：ID=" + to_string(client->id) +
        "，原因=" + reason
    );
}

shared_ptr<ClientSession> getClientById(int clientId)
{
    lock_guard<mutex> lock(clientsMutex);

    for (auto& client : clients)
    {
        unique_lock<mutex> clientLock(client->mtx);

        if (client->id == clientId && client->online)
        {
            return client;
        }
    }

    return nullptr;
}

void listClients()
{
    lock_guard<mutex> lock(clientsMutex);

    cout << endl;
    cout << "================ 终端列表 ================" << endl;
    cout << "ID\t主机名\t\tIP地址\t\t状态\t最后心跳时间" << endl;

    if (clients.empty())
    {
        cout << "当前没有客户端连接" << endl;
        return;
    }

    for (auto& client : clients)
    {
        unique_lock<mutex> clientLock(client->mtx);

        cout << client->id << "\t"
            << client->hostName << "\t\t"
            << client->ip << "\t"
            << (client->online ? "在线" : "离线") << "\t"
            << formatTime(client->lastHeartbeat) << endl;
    }
}

void clientReceiveLoop(shared_ptr<ClientSession> client)
{
    while (running)
    {
        string msg;

        if (!recvMessage(client->socket, msg))
        {
            break;
        }

        if (msg == "HEARTBEAT")
        {
            unique_lock<mutex> lock(client->mtx);
            client->lastHeartbeat = time(nullptr);
        }
        else if (msg.rfind("RESPONSE|", 0) == 0)
        {
            string response = msg.substr(9);

            unique_lock<mutex> lock(client->mtx);
            client->lastResponse = response;
            client->hasResponse = true;
            client->cv.notify_all();
        }
        else
        {
            unique_lock<mutex> lock(client->mtx);
            client->lastResponse = msg;
            client->hasResponse = true;
            client->cv.notify_all();
        }
    }

    if (running)
    {
        markClientOffline(client, "连接断开");
    }
}

void acceptClientLoop(SOCKET serverSocket)
{
    while (running)
    {
        sockaddr_in clientAddr;
        int clientAddrLen = sizeof(clientAddr);

        SOCKET clientSocket = accept(serverSocket, (sockaddr*)&clientAddr, &clientAddrLen);

        if (clientSocket == INVALID_SOCKET)
        {
            if (running)
            {
                cout << "接收客户端连接失败" << endl;
            }

            continue;
        }

        string registerMsg;

        if (!recvMessage(clientSocket, registerMsg))
        {
            cout << "客户端注册失败" << endl;
            closesocket(clientSocket);
            continue;
        }

        auto client = make_shared<ClientSession>();

        client->id = nextClientId++;
        client->socket = clientSocket;
        client->hostName = getHostNameFromRegisterMsg(registerMsg);
        client->ip = inet_ntoa(clientAddr.sin_addr);
        client->online = true;
        client->connectTime = time(nullptr);
        client->lastHeartbeat = time(nullptr);
        client->hasResponse = false;

        {
            lock_guard<mutex> lock(clientsMutex);
            clients.push_back(client);
        }

        cout << endl;
        cout << "新客户端连接成功！" << endl;
        cout << "客户端 ID：" << client->id << endl;
        cout << "主机名：" << client->hostName << endl;
        cout << "IP地址：" << client->ip << endl;

        writeLog(
            "客户端连接：ID=" + to_string(client->id) +
            "，主机名=" + client->hostName +
            "，IP=" + client->ip
        );

        thread recvThread(clientReceiveLoop, client);
        recvThread.detach();
    }
}



void heartbeatMonitorLoop()
{
    while (running)
    {
        this_thread::sleep_for(chrono::seconds(3));

        vector<shared_ptr<ClientSession>> snapshot;

        {
            lock_guard<mutex> lock(clientsMutex);
            snapshot = clients;
        }

        time_t now = time(nullptr);

        for (auto& client : snapshot)
        {
            bool needOffline = false;

            {
                unique_lock<mutex> lock(client->mtx);

                if (client->online && now - client->lastHeartbeat > 15)
                {
                    needOffline = true;
                }
            }

            if (needOffline)
            {
                markClientOffline(client, "心跳超时");
            }
        }
    }
}

void sendCommandToClient(int clientId, const string& command)
{
    auto client = getClientById(clientId);

    if (client == nullptr)
    {
        cout << "没有找到该客户端，或者客户端已经离线" << endl;
        return;
    }

    {
        unique_lock<mutex> lock(client->mtx);
        client->hasResponse = false;
        client->lastResponse.clear();
    }

    writeLog(
        "向客户端 ID=" + to_string(clientId) +
        " 发送命令：" + command
    );
    if (!sendMessage(client->socket, command))
    {
        markClientOffline(client, "发送命令失败");
        return;
    }

    unique_lock<mutex> lock(client->mtx);

    bool ok = client->cv.wait_for(
        lock,
        chrono::seconds(10),
        [&client]()
        {
            return client->hasResponse || !client->online;
        }
    );

    if (!ok)
    {
        cout << "等待客户端返回结果超时" << endl;

        writeLog(
            "客户端 ID=" + to_string(clientId) +
            " 返回结果超时"
        );

        return;
    }

    if (!client->online)
    {
        cout << "客户端已经离线，无法返回结果" << endl;
        return;
    }

    cout << endl;
    cout << "================ 客户端返回结果 ================" << endl;
    cout << client->lastResponse << endl;

    writeLog(
        "客户端 ID=" + to_string(clientId) +
        " 返回结果成功，结果长度=" +
        to_string(client->lastResponse.length())
    );
}

int inputClientId()
{
    cout << "请输入客户端 ID：";

    string input;
    getline(cin, input);

    if (input.empty())
    {
        return -1;
    }

    return atoi(input.c_str());
}

void clientCommandMenu()
{
    int clientId = inputClientId();

    if (clientId <= 0)
    {
        cout << "客户端 ID 输入错误" << endl;
        return;
    }

    while (true)
    {
        cout << endl;
        cout << "========== 客户端操作菜单 ==========" << endl;
        cout << "当前选择客户端 ID：" << clientId << endl;
        cout << "1. 查看系统信息" << endl;
        cout << "2. 查看进程列表" << endl;
        cout << "3. 查看文件目录" << endl;
        cout << "4. 查看磁盘信息" << endl;
        cout << "0. 返回主菜单" << endl;
        cout << "请输入选择：";

        string choice;
        getline(cin, choice);

        string command;

        if (choice == "1")
        {
            command = "SYSTEM_INFO";
        }
        else if (choice == "2")
        {
            command = "PROCESS_LIST";
        }
        else if (choice == "3")
        {
            cout << "请输入要查看的目录，例如 C:\\Users ：";

            string path;
            getline(cin, path);

            if (path.empty())
            {
                path = "C:\\";
            }

            command = "FILE_LIST|" + path;
        }
        else if (choice == "4")
        {
            command = "DISK_INFO";
        }
        else if (choice == "0")
        {
            break;
        }
        else
        {
            cout << "输入无效，请重新输入" << endl;
            continue;
        }

        sendCommandToClient(clientId, command);
    }
}

int main()
{
    WSAData wsaData;

    if (WSAStartup(MAKEWORD(2, 2), &wsaData) != 0)
    {
        cout << "WSAStartup 初始化失败" << endl;
        return 1;
    }

    SOCKET serverSocket = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);

    if (serverSocket == INVALID_SOCKET)
    {
        cout << "创建 socket 失败" << endl;
        WSACleanup();
        return 1;
    }

    sockaddr_in serverAddr;
    serverAddr.sin_family = AF_INET;
    serverAddr.sin_port = htons(8888);
    serverAddr.sin_addr.s_addr = INADDR_ANY;

    if (bind(serverSocket, (sockaddr*)&serverAddr, sizeof(serverAddr)) == SOCKET_ERROR)
    {
        cout << "绑定端口失败，可能 8888 端口被占用" << endl;
        closesocket(serverSocket);
        WSACleanup();
        return 1;
    }

    if (listen(serverSocket, 10) == SOCKET_ERROR)
    {
        cout << "监听失败" << endl;
        closesocket(serverSocket);
        WSACleanup();
        return 1;
    }

    cout << "====================================" << endl;
    cout << "  带心跳检测的终端管理系统服务端已启动" << endl;
    cout << "  正在监听端口：8888" << endl;
    cout << "  可以启动多个 TerminalClient 客户端" << endl;
    cout << "====================================" << endl;
    writeLog("服务端启动，监听端口 8888");

    thread acceptThread(acceptClientLoop, serverSocket);
    acceptThread.detach();

    thread heartbeatThread(heartbeatMonitorLoop);
    heartbeatThread.detach();

    while (true)
    {
        cout << endl;
        cout << "========== 终端管理系统主菜单 ==========" << endl;
        cout << "1. 查看终端列表" << endl;
        cout << "2. 选择客户端并执行操作" << endl;
        cout << "3. 查看服务端日志" << endl;
        cout << "0. 退出服务端" << endl;
        cout << "请输入选择：";

        string choice;
        getline(cin, choice);

        if (choice == "1")
        {
            listClients();
        }
        else if (choice == "2")
        {
            listClients();
            clientCommandMenu();
        }
        else if (choice == "3")
        {
            showLogFile();
        }
        else if (choice == "0")
        {
            break;
        }
        else
        {
            cout << "输入无效，请重新输入" << endl;
        }
    }

    running = false;

    {
        lock_guard<mutex> lock(clientsMutex);

        for (auto& client : clients)
        {
            unique_lock<mutex> clientLock(client->mtx);

            if (client->online)
            {
                sendMessage(client->socket, "EXIT");
                closesocket(client->socket);
                client->online = false;
                client->cv.notify_all();
            }
        }
    }

    closesocket(serverSocket);
    WSACleanup();

    writeLog("服务端退出");
    cout << "服务端已退出" << endl;

    return 0;
}