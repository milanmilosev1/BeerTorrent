#pragma once
#include "list.h"

template <typename T>
class Queue 
{
private:
	List<T> data;

public:
	void enqueue(const T&);
	bool dequeue(const T&);
	bool empty() const;
	size_t size() const;
};

template<typename T>
void Queue<T>::enqueue(const T& value)
{
	data.push_back(value);
}

template<typename T>
bool Queue<T>::dequeue(const T& value)
{
	return data.pop_front(value);
}

template<typename T>
bool Queue<T>::empty() const
{
	return data.empty();
}

template<typename T>
size_t Queue<T>::size() const
{
	return data.size();
}
