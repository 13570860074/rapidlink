#pragma once
#include "StdAfx.h"
#include "QString.h"
#include "QList.h"




class FEventItem 
{
public:
    FEventItem()
    {
        this->Id = -1;
        this->MsgId = -1;
        this->function = NULL;
    }
    ~FEventItem()
    {

    }


public:
    int Id;
    int MsgId;
    void *function;
};


typedef void(*fun)(void* _p1, void* _p2, void* _p3, void* _p4, void* _p5);
class FEvent
{
public:
    FEvent()
    {
        this->Index = 0;
        this->pItems = new QList<FEventItem*>();
    }
    ~FEvent()
    {

    }

private:
    int Index;
    QList<FEventItem*>* pItems;


public:
    //触发事件
    void Emit(int _MsgId, void* _p1 = NULL, void* _p2 = NULL, void* _p3 = NULL, void* _p4 = NULL, void* _p5 = NULL)
    {
        do {
            //获得事件
            for (int i = 0; i < this->pItems->length(); i++) {
                if (this->pItems->at(i)->MsgId == _MsgId) {
                    fun(this->pItems->at(i)->function)(_p1, _p2, _p3, _p4, _p5);
                }
            }
        } while (false);
    }
    void dispatchEvent(int _MsgId, void* _p1 = NULL, void* _p2 = NULL, void* _p3 = NULL, void* _p4 = NULL, void* _p5 = NULL)
    {
        this->Emit(_MsgId, _p1, _p2, _p3, _p4, _p5);
    }

    //监听事件
    int on(int _MsgId, void *_function)
    {
        FEventItem *pEventItem = new FEventItem();
        pEventItem->Id = this->Index++;
        pEventItem->MsgId = _MsgId;
        pEventItem->function = _function;
        this->pItems->append(pEventItem);
        return pEventItem->Id;
    }
    int addEventListener(int _MsgId, void* _function)
    {
        return this->on(_MsgId, _function);
    }

    //移除事件
    void removeListener(int _MsgId, void *_function) {
        for (int i = this->pItems->length() - 1; i >= 0; i--) {
            if (this->pItems->at(i)->MsgId == _MsgId && this->pItems->at(i)->function == _function) {
                FEventItem* pEventItem = this->pItems->at(i);
                this->pItems->removeAt(i);
                delete pEventItem;
            }
        }
    }
    void removeEventListener(int _MsgId, void* _function) {
        this->removeListener(_MsgId, _function);
    }


    //通过Id移除事件
    void removeListenerId(int _Id) {
        for (int i = 0; i < this->pItems->length(); i++) {
            if (this->pItems->at(i)->Id == _Id) {
                FEventItem* pEventItem = this->pItems->at(i);
                this->pItems->removeAt(i);
                delete pEventItem;
                break;
            }
        }
    }
    void removeEventListenerId(int _Id) {
        this->removeListenerId(_Id);
    }


    //移除所有事件
    void removeAllListeners(int _MsgId = -1) {
        for (int i = this->pItems->length() - 1; i >= 0; i--)
        {
            if (this->pItems->at(i)->MsgId == _MsgId || _MsgId == -1) {
                this->removeListenerId(this->pItems->at(i)->Id);
            }
        }
    }
    void removeAllEventListeners(int _MsgId = -1) {
        this->removeAllListeners(_MsgId);
    }
};
