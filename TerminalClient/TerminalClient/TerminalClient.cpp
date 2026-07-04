#define _WINSOCK_DEPRECATED_NO_WARNINGS

#include <iostream>
#include <string>
#include <sstream>
#include <thread>
#include <atomic>
#include <mutex>
#include <chrono>
#include <map>
#include <memory>

#include <winsock2.h>
#include <ws2tcpip.h>
#include <windows.h>
#include <tlhelp32.h>
#include <filesystem>

#pragma comment(lib, "ws2_32.lib")

using namespace std;
namespace fs = std::filesystem;

mutex sendMutex;

// ====================== 网络通信基础函数 ======================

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

bool safeSendMessage(SOCKET s, const string& msg)
{
    lock_guard<mutex> lock(sendMutex);
    return sendMessage(s, msg);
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

// ====================== 工具函数 ======================

string getComputerNameText()
{
    char name[256];
    DWORD size = 256;

    if (GetComputerNameA(name, &size))
    {
        return string(name);
    }

    return "Unknown";
}

// ====================== 插件基类 ======================

class IPlugin
{
public:
    virtual ~IPlugin() {}

    virtual string getName() = 0;

    virtual string execute(const string& args) = 0;
};

// ====================== 系统信息插件 ======================

class SystemInfoPlugin : public IPlugin
{
public:
    string getName() override
    {
        return "SYSTEM_INFO";
    }

    string execute(const string& args) override
    {
        ostringstream oss;

        SYSTEM_INFO sysInfo;
        GetSystemInfo(&sysInfo);

        MEMORYSTATUSEX memInfo;
        memInfo.dwLength = sizeof(memInfo);
        GlobalMemoryStatusEx(&memInfo);

        oss << "【系统信息插件 SystemInfoPlugin】" << endl;
        oss << "主机名：" << getComputerNameText() << endl;
        oss << "操作系统：Windows" << endl;
        oss << "处理器核心数：" << sysInfo.dwNumberOfProcessors << endl;
        oss << "页面大小：" << sysInfo.dwPageSize << " 字节" << endl;
        oss << "物理内存总量：" << memInfo.ullTotalPhys / 1024 / 1024 << " MB" << endl;
        oss << "可用物理内存：" << memInfo.ullAvailPhys / 1024 / 1024 << " MB" << endl;
        oss << "内存使用率：" << memInfo.dwMemoryLoad << "%" << endl;

        return oss.str();
    }
};

// ====================== 磁盘信息插件 ======================

class DiskInfoPlugin : public IPlugin
{
public:
    string getName() override
    {
        return "DISK_INFO";
    }

    string execute(const string& args) override
    {
        ostringstream oss;

        oss << "【磁盘信息插件 DiskInfoPlugin】" << endl;

        DWORD drives = GetLogicalDrives();

        for (int i = 0; i < 26; i++)
        {
            if (drives & (1 << i))
            {
                char rootPath[] = "A:\\";
                rootPath[0] = char('A' + i);

                UINT type = GetDriveTypeA(rootPath);

                if (type == DRIVE_FIXED || type == DRIVE_REMOVABLE)
                {
                    ULARGE_INTEGER freeBytesAvailable;
                    ULARGE_INTEGER totalNumberOfBytes;
                    ULARGE_INTEGER totalNumberOfFreeBytes;

                    if (GetDiskFreeSpaceExA(
                        rootPath,
                        &freeBytesAvailable,
                        &totalNumberOfBytes,
                        &totalNumberOfFreeBytes))
                    {
                        oss << rootPath << endl;
                        oss << "  总容量：" << totalNumberOfBytes.QuadPart / 1024 / 1024 / 1024 << " GB" << endl;
                        oss << "  剩余空间：" << totalNumberOfFreeBytes.QuadPart / 1024 / 1024 / 1024 << " GB" << endl;
                    }
                }
            }
        }

        return oss.str();
    }
};

// ====================== 进程列表插件 ======================

class ProcessListPlugin : public IPlugin
{
public:
    string getName() override
    {
        return "PROCESS_LIST";
    }

    string execute(const string& args) override
    {
        ostringstream oss;

        oss << "【进程列表插件 ProcessListPlugin】" << endl;

        HANDLE snapshot = CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS, 0);

        if (snapshot == INVALID_HANDLE_VALUE)
        {
            return "获取进程快照失败";
        }

        PROCESSENTRY32 pe;
        pe.dwSize = sizeof(PROCESSENTRY32);

        oss << "PID\t进程名" << endl;

        if (Process32First(snapshot, &pe))
        {
            do
            {
#ifdef UNICODE
                char exeName[MAX_PATH];

                WideCharToMultiByte(
                    CP_ACP,
                    0,
                    pe.szExeFile,
                    -1,
                    exeName,
                    MAX_PATH,
                    NULL,
                    NULL
                );

                oss << pe.th32ProcessID << "\t" << exeName << endl;
#else
                oss << pe.th32ProcessID << "\t" << pe.szExeFile << endl;
#endif

            } while (Process32Next(snapshot, &pe));
        }

        CloseHandle(snapshot);

        return oss.str();
    }
};

// ====================== 文件目录插件 ======================

class FileListPlugin : public IPlugin
{
public:
    string getName() override
    {
        return "FILE_LIST";
    }

    string execute(const string& args) override
    {
        ostringstream oss;

        string path = args;

        if (path.empty())
        {
            path = "C:\\";
        }

        oss << "【文件目录插件 FileListPlugin】" << endl;

        try
        {
            oss << "目录：" << path << endl;

            for (const auto& entry : fs::directory_iterator(path))
            {
                if (entry.is_directory())
                {
                    oss << "[DIR]  ";
                }
                else
                {
                    oss << "[FILE] ";
                }

                oss << entry.path().filename().string() << endl;
            }
        }
        catch (const exception& e)
        {
            oss << "读取目录失败：" << e.what() << endl;
            oss << "可能原因：路径不存在，或者没有权限访问" << endl;
        }

        return oss.str();
    }
};

// ====================== 插件管理器 ======================

class PluginManager
{
private:
    map<string, shared_ptr<IPlugin>> plugins;

public:
    void registerPlugin(shared_ptr<IPlugin> plugin)
    {
        plugins[plugin->getName()] = plugin;
    }

    string executeCommand(const string& command)
    {
        string pluginName;
        string args;

        size_t pos = command.find('|');

        if (pos == string::npos)
        {
            pluginName = command;
            args = "";
        }
        else
        {
            pluginName = command.substr(0, pos);
            args = command.substr(pos + 1);
        }

        auto it = plugins.find(pluginName);

        if (it == plugins.end())
        {
            return "未找到对应插件：" + pluginName;
        }

        return it->second->execute(args);
    }

    string getPluginList()
    {
        ostringstream oss;

        oss << "当前已加载插件：" << endl;

        for (const auto& item : plugins)
        {
            oss << "- " << item.first << endl;
        }

        return oss.str();
    }
};

// ====================== 心跳线程 ======================

void heartbeatLoop(SOCKET clientSocket, atomic<bool>& clientRunning)
{
    while (clientRunning)
    {
        this_thread::sleep_for(chrono::seconds(5));

        if (!clientRunning)
        {
            break;
        }

        if (!safeSendMessage(clientSocket, "HEARTBEAT"))
        {
            cout << "发送心跳失败，服务端可能已断开" << endl;
            clientRunning = false;
            break;
        }

        cout << "已发送心跳包" << endl;
    }
}

// ====================== 主函数 ======================

int main()
{
    // 1. 初始化插件管理器
    PluginManager pluginManager;

    pluginManager.registerPlugin(make_shared<SystemInfoPlugin>());
    pluginManager.registerPlugin(make_shared<ProcessListPlugin>());
    pluginManager.registerPlugin(make_shared<FileListPlugin>());
    pluginManager.registerPlugin(make_shared<DiskInfoPlugin>());

    cout << "插件初始化完成" << endl;
    cout << pluginManager.getPluginList() << endl;

    // 2. 初始化 WinSock
    WSAData wsaData;

    if (WSAStartup(MAKEWORD(2, 2), &wsaData) != 0)
    {
        cout << "WSAStartup 初始化失败" << endl;
        return 1;
    }

    // 3. 创建客户端 socket
    SOCKET clientSocket = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);

    if (clientSocket == INVALID_SOCKET)
    {
        cout << "创建 socket 失败" << endl;
        WSACleanup();
        return 1;
    }

    // 4. 设置服务端地址
    sockaddr_in serverAddr;
    serverAddr.sin_family = AF_INET;
    serverAddr.sin_port = htons(8888);
    serverAddr.sin_addr.s_addr = inet_addr("127.0.0.1");

    cout << "正在连接服务端 127.0.0.1:8888 ..." << endl;

    // 5. 连接服务端
    if (connect(clientSocket, (sockaddr*)&serverAddr, sizeof(serverAddr)) == SOCKET_ERROR)
    {
        cout << "连接服务端失败，请确认服务端已经启动" << endl;
        closesocket(clientSocket);
        WSACleanup();
        return 1;
    }

    cout << "连接服务端成功" << endl;

    // 6. 向服务端注册
    string registerMsg = "REGISTER|" + getComputerNameText();
    safeSendMessage(clientSocket, registerMsg);

    // 7. 启动心跳线程
    atomic<bool> clientRunning(true);

    thread heartbeatThread(heartbeatLoop, clientSocket, ref(clientRunning));

    // 8. 接收服务端命令，交给插件管理器执行
    while (clientRunning)
    {
        string command;

        if (!recvMessage(clientSocket, command))
        {
            cout << "服务端已断开" << endl;
            clientRunning = false;
            break;
        }

        cout << "收到服务端命令：" << command << endl;

        if (command == "EXIT")
        {
            clientRunning = false;
            break;
        }

        string result = pluginManager.executeCommand(command);

        safeSendMessage(clientSocket, "RESPONSE|" + result);
    }

    // 9. 退出清理
    clientRunning = false;

    if (heartbeatThread.joinable())
    {
        heartbeatThread.join();
    }

    closesocket(clientSocket);
    WSACleanup();

    cout << "客户端已退出" << endl;

    return 0;
}
