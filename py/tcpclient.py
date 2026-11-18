import socket
import sys


def main():
    try:
        with socket.create_connection(("127.0.0.1", 8080), timeout=5) as client:
            print("已连接到 127.0.0.1:8080")
            print("请输入要发送的数据：")
            data = input()
            print("发送数据：", data)
            client.sendall(data.encode("utf-8"))
            print("等待服务器响应...")
            data = client.recv(1024)
            print("服务器响应：", data.decode("utf-8"))
            input("按回车断开连接... ")


    except (KeyboardInterrupt, EOFError):
        return 0
    except OSError as error:
        print(f"连接失败：{error}", file=sys.stderr)
        return 1
    return 0


if __name__ == "__main__":
    sys.exit(main())
