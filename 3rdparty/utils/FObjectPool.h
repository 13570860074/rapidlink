#ifndef FOBJECTPOOL_H
#define FOBJECTPOOL_H

#include <memory>
#include <mutex>
#include <vector>

template <typename T>
class FObjectPool
{
public:
    T *acquire()
    {
        std::lock_guard<std::mutex> lock(m_mutex);

        if (m_free.empty())
        {
            m_objects.push_back(std::unique_ptr<T>(new T()));
            return m_objects.back().get();
        }

        T *object = m_free.back();
        m_free.pop_back();
        return object;
    }

    void release(T *object)
    {
        if (object == nullptr)
        {
            return;
        }

        std::lock_guard<std::mutex> lock(m_mutex);
        m_free.push_back(object);
    }

private:
    std::mutex m_mutex;
    std::vector<std::unique_ptr<T>> m_objects; // 持有对象，地址稳定
    std::vector<T *> m_free;                   // 空闲对象
};

#endif
