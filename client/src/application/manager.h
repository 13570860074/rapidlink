#ifndef RAPIDLINK_CLIENT_MANAGER_H
#define RAPIDLINK_CLIENT_MANAGER_H

#include <vector>

/**
 * Native Manager 基类。
 *
 * Manager 构造时自动加入统一初始化列表，Application 创建完所有模块后
 * 只需要按注册顺序调用一次 onInit()。
 */
class FManager
{
public:
	/** 注册当前 Manager 到全局初始化列表。 */
	FManager();
	/** 从全局初始化列表移除当前 Manager。 */
	virtual ~FManager();

	FManager(const FManager &) = delete;
	FManager &operator=(const FManager &) = delete;

	/** 当前 Application 中已经构造的 Manager。 */
	static std::vector<FManager *> m_managers;

	/** 子类初始化钩子。 */
	virtual void onInit();
};

#endif
