# TINY！
## framework
```sh
.
├── conf # slg 的配置
├── docker # docker
│   ├── init
│   └── pg
│       └── init
├── examples # playgroud
├── framework # 框架
│   ├── tinyco # 协程部分
│   ├── tinydb # db
│   ├── tinyserver # server框架
│   └── tinyutil # util那些
├── service # 实际业务
│   └── slg # slg游戏的后台
│       ├── comp # 组件，按理说一个服务就是一坨组件，走游戏逻辑的
│       ├── data # 数据，数据相关的，封一下db那些
│       ├── handlers # handler，实际暴露给客户端的msg接口们
│       └── pb # protobuf定义文件
└── tests # 测试，目前主要给框架的
```
## TODO
- [x] TCP
- [] Logger + ErrorCode
- [] Signal + Shutdown
- [] GeneralTimer + TimeoutClose
- [x] Handler
- [] Config
- [] Monitor
- [x] Coroutine
- [] Redis
- [] Mongo, maybe i dont need this?
- [] lua
- [x] protobuf
- [] etcd? i have use zookeeper before
- [x] postgres, reconnect todo
- [x] ws
- [] rpc, with codegen? or maybe not?

## known issue
### coroutine: 
实际上不应该在coroutine外去yield或者别的，但是没有检查现在，靠自觉了
不过感觉可以搞个直接报错
