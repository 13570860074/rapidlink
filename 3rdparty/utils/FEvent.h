#ifndef FEVENT_H
#define FEVENT_H

#include <cstddef>
#include <unordered_map>
#include <vector>

class FEventItem
{
public:
	FEventItem() : Id(-1), function(nullptr), lpParamter(nullptr) {}

	int Id;
	void *function; /** C 函数指针 */
	void *lpParamter;
};

class FEventItemGroup : public std::vector<FEventItem *>
{
public:
	~FEventItemGroup()
	{
		for (std::size_t i = 0; i < this->size(); ++i)
			delete (*this)[i];
	}
};

class FEvent
{
public:
	FEvent() : m_index(0)
	{
		for (int i = 0; i < kFastGroupCount; ++i)
		{
			m_fastGroups[i] = nullptr;
		}
	}
	virtual ~FEvent()
	{
		for (int i = 0; i < kFastGroupCount; ++i)
		{
			delete m_fastGroups[i];
		}
		for (std::unordered_map<int, FEventItemGroup *>::iterator it = m_groups.begin(); it != m_groups.end(); ++it)
			delete it->second;
	}

private:
	/** 禁止拷贝（持有堆内存，拷贝语义危险） */
	FEvent(const FEvent &);
	FEvent &operator=(const FEvent &);

	static const int kFastGroupCount = 16;

	int m_index;
	FEventItemGroup *m_fastGroups[kFastGroupCount];
	std::unordered_map<int, FEventItemGroup *> m_groups; /** O(1) MsgId 查找 */

	/** 取得或创建 MsgId 对应的 Group */
	FEventItemGroup *getOrCreateGroup(int msgId)
	{
		if (msgId >= 0 && msgId < kFastGroupCount)
		{
			if (m_fastGroups[msgId] == nullptr)
			{
				m_fastGroups[msgId] = new FEventItemGroup();
			}
			return m_fastGroups[msgId];
		}
		auto it = m_groups.find(msgId);
		if (it != m_groups.end())
		{
			return it->second;
		}
		FEventItemGroup *g = new FEventItemGroup();
		m_groups[msgId] = g;
		return g;
	}

	/** 将已构造好的 item 插入 group 并返回其 Id */
	int addItem(int msgId, FEventItem *item)
	{
		item->Id = m_index++;
		getOrCreateGroup(msgId)->push_back(item);
		return item->Id;
	}

public:
	/** 触发事件（兼容 0 个及任意数量参数） */
	template <typename... Args>
	void _emit(int msgId, Args... args)
	{
		FEventItemGroup *group = nullptr;
		if (msgId >= 0 && msgId < kFastGroupCount)
		{
			group = m_fastGroups[msgId];
		}
		else
		{
			auto it = m_groups.find(msgId);
			if (it != m_groups.end())
			{
				group = it->second;
			}
		}
		if (group == nullptr || group->empty())
		{
			return;
		}
		/** 单监听器快路径：零堆分配 */
		if (group->size() == 1U)
		{
			FEventItem *e = (*group)[0];
			if (e->function)
			{
				((void (*)(void *, Args...))e->function)(e->lpParamter, args...);
			}
			return;
		}
		/** 多监听器时拷贝一份指针列表，防止回调内 remove 导致迭代器失效 */
		std::vector<FEventItem *> items(*group);
		for (std::size_t i = 0; i < items.size(); ++i)
		{
			FEventItem *e = items[i];
			if (e->function)
			{
				((void (*)(void *, Args...))e->function)(e->lpParamter, args...);
			}
		}
	}

	/** 监听事件 —— 函数指针版 */
	int on(int msgId, void *function, void *lpParamter)
	{
		FEventItem *item = new FEventItem();
		item->function = function;
		item->lpParamter = lpParamter;
		return addItem(msgId, item);
	}

	/** 按 Id 移除 */
	void removeListenerId(int id)
	{
		for (int i = 0; i < kFastGroupCount; ++i)
		{
			if (m_fastGroups[i] == nullptr)
			{
				continue;
			}
			FEventItemGroup &group = *m_fastGroups[i];
			for (auto it = group.begin(); it != group.end(); ++it)
			{
				if ((*it)->Id == id)
				{
					delete *it;
					group.erase(it);
					return;
				}
			}
		}
		for (std::unordered_map<int, FEventItemGroup *>::iterator groupIt = m_groups.begin(); groupIt != m_groups.end(); ++groupIt)
		{
			FEventItemGroup &group = *groupIt->second;
			for (auto it = group.begin(); it != group.end(); ++it)
			{
				if ((*it)->Id == id)
				{
					delete *it;
					group.erase(it);
					return;
				}
			}
		}
	}
};

#endif
