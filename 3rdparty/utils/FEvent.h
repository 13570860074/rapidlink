#ifndef FEVENT_H
#define FEVENT_H

#include <vector>
#include <functional>
#include <unordered_map>
#include <algorithm>

class FEventItem
{
public:
	FEventItem() : Id(-1), function(nullptr), lpParamter(nullptr), priority(0) {}
	~FEventItem() {}

	int Id;
	void *function;					/** C 函数指针（与 callback 二选一） */
	std::function<void()> callback; /** std::function 包装（存任意签名，调用时按需强转） */
	void *lpParamter;
	unsigned int priority; /** 优先级，越大越先执行 */
};

class FEventItemGroup : public std::vector<FEventItem *>
{
public:
	FEventItemGroup() : MsgId(0) {}
	~FEventItemGroup()
	{
		for (size_t i = 0; i < this->size(); ++i)
			delete (*this)[i];
	}

	int MsgId;

	/** 按优先级降序插入（priority 越大越靠前；相同则追加到末尾） */
	void push_back(FEventItem *item)
	{
		auto it = std::find_if(begin(), end(), [&](FEventItem *e)
							   { return item->priority > e->priority; });
		insert(it, item);
	}
};

class FEvent
{
public:
	FEvent() : m_index(0) {}
	virtual ~FEvent()
	{
		for (std::unordered_map<int, FEventItemGroup *>::iterator it = m_groups.begin(); it != m_groups.end(); ++it)
			delete it->second;
	}

private:
	/** 禁止拷贝（持有堆内存，拷贝语义危险） */
	FEvent(const FEvent &);
	FEvent &operator=(const FEvent &);

	int m_index;
	std::unordered_map<int, FEventItemGroup *> m_groups; /** O(1) MsgId 查找 */

	/** 取得或创建 MsgId 对应的 Group */
	FEventItemGroup *getOrCreateGroup(int msgId)
	{
		auto it = m_groups.find(msgId);
		if (it != m_groups.end())
		{
			return it->second;
		}
		FEventItemGroup *g = new FEventItemGroup();
		g->MsgId = msgId;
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
	/** 触发事件（无参） */
	void _emit(int msgId)
	{
		auto it = m_groups.find(msgId);
		if (it == m_groups.end() || it->second->empty())
		{
			return;
		}
		/** 单监听器快路径：避免每次派发都在堆上拷贝 std::vector */
		if (it->second->size() == 1U)
		{
			FEventItem *e = (*it->second)[0];
			if (e->function)
			{
				((void (*)(void *))e->function)(e->lpParamter);
			}
			if (e->callback)
			{
				e->callback();
			}
			return;
		}
		/** 多监听器时拷贝一份指针列表，防止回调内 remove 导致迭代器失效 */
		std::vector<FEventItem *> items(*it->second);
		for (size_t i = 0; i < items.size(); ++i)
		{
			FEventItem *e = items[i];
			if (e->function)
			{
				((void (*)(void *))e->function)(e->lpParamter);
			}
			if (e->callback)
			{
				e->callback();
			}
		}
	}

	/** 触发事件 */
#if !defined(_MSC_VER) || _MSC_VER > 1700
	template <typename... Args>
	void _emit(int msgId, Args... args)
	{
		auto it = m_groups.find(msgId);
		if (it == m_groups.end() || it->second->empty())
		{
			return;
		}
		/** 单监听器快路径：零堆分配 */
		if (it->second->size() == 1U)
		{
			FEventItem *e = (*it->second)[0];
			if (e->function)
			{
				((void (*)(void *, Args...))e->function)(e->lpParamter, args...);
			}
			if (e->callback)
			{
				auto cb = (std::function<void(Args...)> &)e->callback;
				cb(args...);
			}
			return;
		}
		std::vector<FEventItem *> items(*it->second);
		for (size_t i = 0; i < items.size(); ++i)
		{
			FEventItem *e = items[i];
			if (e->function)
			{
				((void (*)(void *, Args...))e->function)(e->lpParamter, args...);
			}
			if (e->callback)
			{
				/** 原设计：以 reinterpret 方式将 void() 强转为实际签名 */
				auto cb = (std::function<void(Args...)> &)e->callback;
				cb(args...);
			}
		}
	}
#else
	template <typename A1>
	void _emit(int msgId, A1 a1)
	{
		auto it = m_groups.find(msgId);
		if (it == m_groups.end())
		{
			return;
		}
		std::vector<FEventItem *> items(*it->second);
		for (size_t i = 0; i < items.size(); ++i)
		{
			FEventItem *e = items[i];
			if (e->function)
			{
				((void (*)(void *, A1))e->function)(e->lpParamter, a1);
			}
		}
	}

	template <typename A1, typename A2>
	void _emit(int msgId, A1 a1, A2 a2)
	{
		auto it = m_groups.find(msgId);
		if (it == m_groups.end())
		{
			return;
		}
		std::vector<FEventItem *> items(*it->second);
		for (size_t i = 0; i < items.size(); ++i)
		{
			FEventItem *e = items[i];
			if (e->function)
			{
				((void (*)(void *, A1, A2))e->function)(e->lpParamter, a1, a2);
			}
		}
	}

	template <typename A1, typename A2, typename A3>
	void _emit(int msgId, A1 a1, A2 a2, A3 a3)
	{
		auto it = m_groups.find(msgId);
		if (it == m_groups.end())
		{
			return;
		}
		std::vector<FEventItem *> items(*it->second);
		for (size_t i = 0; i < items.size(); ++i)
		{
			FEventItem *e = items[i];
			if (e->function)
			{
				((void (*)(void *, A1, A2, A3))e->function)(e->lpParamter, a1, a2, a3);
			}
		}
	}

	template <typename A1, typename A2, typename A3, typename A4>
	void _emit(int msgId, A1 a1, A2 a2, A3 a3, A4 a4)
	{
		auto it = m_groups.find(msgId);
		if (it == m_groups.end())
		{
			return;
		}
		std::vector<FEventItem *> items(*it->second);
		for (size_t i = 0; i < items.size(); ++i)
		{
			FEventItem *e = items[i];
			if (e->function)
			{
				((void (*)(void *, A1, A2, A3, A4))e->function)(e->lpParamter, a1, a2, a3, a4);
			}
		}
	}

	template <typename A1, typename A2, typename A3, typename A4, typename A5>
	void _emit(int msgId, A1 a1, A2 a2, A3 a3, A4 a4, A5 a5)
	{
		auto it = m_groups.find(msgId);
		if (it == m_groups.end())
		{
			return;
		}
		std::vector<FEventItem *> items(*it->second);
		for (size_t i = 0; i < items.size(); ++i)
		{
			FEventItem *e = items[i];
			if (e->function)
			{
				((void (*)(void *, A1, A2, A3, A4, A5))e->function)(e->lpParamter, a1, a2, a3, a4, a5);
			}
		}
	}

	template <typename A1, typename A2, typename A3, typename A4, typename A5, typename A6>
	void _emit(int msgId, A1 a1, A2 a2, A3 a3, A4 a4, A5 a5, A6 a6)
	{
		auto it = m_groups.find(msgId);
		if (it == m_groups.end())
		{
			return;
		}
		std::vector<FEventItem *> items(*it->second);
		for (size_t i = 0; i < items.size(); ++i)
		{
			FEventItem *e = items[i];
			if (e->function)
			{
				((void (*)(void *, A1, A2, A3, A4, A5, A6))e->function)(e->lpParamter, a1, a2, a3, a4, a5, a6);
			}
		}
	}

	template <typename A1, typename A2, typename A3, typename A4, typename A5, typename A6, typename A7>
	void _emit(int msgId, A1 a1, A2 a2, A3 a3, A4 a4, A5 a5, A6 a6, A7 a7)
	{
		auto it = m_groups.find(msgId);
		if (it == m_groups.end())
		{
			return;
		}
		std::vector<FEventItem *> items(*it->second);
		for (size_t i = 0; i < items.size(); ++i)
		{
			FEventItem *e = items[i];
			if (e->function)
			{
				((void (*)(void *, A1, A2, A3, A4, A5, A6, A7))e->function)(e->lpParamter, a1, a2, a3, a4, a5, a6, a7);
			}
		}
	}

	template <typename A1, typename A2, typename A3, typename A4, typename A5, typename A6, typename A7, typename A8>
	void _emit(int msgId, A1 a1, A2 a2, A3 a3, A4 a4, A5 a5, A6 a6, A7 a7, A8 a8)
	{
		auto it = m_groups.find(msgId);
		if (it == m_groups.end())
		{
			return;
		}
		std::vector<FEventItem *> items(*it->second);
		for (size_t i = 0; i < items.size(); ++i)
		{
			FEventItem *e = items[i];
			if (e->function)
			{
				((void (*)(void *, A1, A2, A3, A4, A5, A6, A7, A8))e->function)(e->lpParamter, a1, a2, a3, a4, a5, a6, a7, a8);
			}
		}
	}
#endif

	/** 监听事件 —— 函数指针版 */
	int on(int msgId, void *function, void *lpParamter, unsigned int priority = 0)
	{
		FEventItem *item = new FEventItem();
		item->function = function;
		item->lpParamter = lpParamter;
		item->priority = priority;
		return addItem(msgId, item);
	}
	int addEventListener(int msgId, void *function, void *lpParamter, unsigned int priority = 0)
	{
		return on(msgId, function, lpParamter, priority);
	}

	/** 监听事件 —— std::function 版（变参模板，替代原来 10 个重载） */
#if !defined(_MSC_VER) || _MSC_VER > 1700
	template <typename... Args>
	int on(int msgId, std::function<void(Args...)> fun, unsigned int priority = 0)
	{
		FEventItem *item = new FEventItem();
		item->callback = (std::function<void()> &)fun; /** 同原设计，存储时强转 */
		item->priority = priority;
		return addItem(msgId, item);
	}
#endif

	/** 按函数指针移除 */
	void removeListener(int msgId, void *function)
	{
		auto it = m_groups.find(msgId);
		if (it == m_groups.end())
		{
			return;
		}
		auto &group = *it->second;
		for (auto git = group.begin(); git != group.end(); ++git)
		{
			if ((*git)->function == function)
			{
				delete *git;
				group.erase(git);
				break;
			}
		}
	}
	void removeEventListener(int msgId, void *function)
	{
		removeListener(msgId, function);
	}

	/** 按 Id 移除 */
	void removeListenerId(int id)
	{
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
	void removeEventListenerId(int id)
	{
		removeListenerId(id);
	}

	/** 移除所有事件 */
	void removeAllListeners()
	{
		for (std::unordered_map<int, FEventItemGroup *>::iterator it = m_groups.begin(); it != m_groups.end(); ++it)
			delete it->second;
		m_groups.clear();
	}
	void removeAllListeners(int msgId)
	{
		auto it = m_groups.find(msgId);
		if (it == m_groups.end())
		{
			return;
		}
		delete it->second;
		m_groups.erase(it);
	}

	/** 查询监听器顺序（在同 MsgId 列表中的下标） */
	int order(void *fun) const
	{
		for (std::unordered_map<int, FEventItemGroup *>::const_iterator it = m_groups.begin(); it != m_groups.end(); ++it)
		{
			const FEventItemGroup &group = *it->second;
			for (size_t u = 0; u < group.size(); u++)
				if (group[u]->function == fun)
				{
					return (int)u;
				}
		}
		return -1;
	}
	int order(int msgId, void *fun) const
	{
		auto it = m_groups.find(msgId);
		if (it == m_groups.end())
		{
			return -1;
		}
		const auto &group = *it->second;
		for (size_t u = 0; u < group.size(); u++)
			if (group[u]->function == fun)
			{
				return (int)u;
			}
		return -1;
	}
};

#endif
