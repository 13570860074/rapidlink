#include "manager.h"

#include <algorithm>

std::vector<FManager *> FManager::m_managers;

/** 构造时注册到 Application 的统一初始化列表。 */
FManager::FManager()
{
	this->m_managers.push_back(this);
}

/** 析构时移出初始化列表，避免留下悬空 Manager 指针。 */
FManager::~FManager()
{
	const auto it = std::find(this->m_managers.begin(), this->m_managers.end(), this);
	if (it != this->m_managers.end())
	{
		this->m_managers.erase(it);
	}
}

/** 默认不执行初始化动作。 */
void FManager::onInit()
{
}
