#pragma once

#include <QString>

namespace Branding {

inline QString systemName()
{
    return QStringLiteral("XX设备采集系统");
}

inline QString shortSystemName()
{
    return QStringLiteral("XX采集");
}

inline QString brandEyebrow()
{
    return QStringLiteral("设备采集平台");
}

inline QString brandSubtitle()
{
    return QStringLiteral("本地设备接入、采集与上传控制台");
}

inline QString brandIconResource()
{
    return QStringLiteral(":/icons/gateway.svg");
}

inline QString appIconResource()
{
    return QStringLiteral(":/icons/gateway.ico");
}

inline QString bootstrapTitle()
{
    return QStringLiteral("首次初始化");
}

inline QString bootstrapSubtitle()
{
    return QStringLiteral("设置管理员密码并完成系统启用");
}

inline QString loginTitle()
{
    return QStringLiteral("管理员登录");
}

inline QString loginSubtitle()
{
    return QStringLiteral("请输入管理员账号与密码");
}

}  // namespace Branding
