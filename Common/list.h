#pragma once

template <typename T>
class List
{
private:
	struct Node
	{
		T data;
		Node* next;

		Node(T value) : data(value), next(nullptr) {}
	};

	Node* head;
	Node* tail;
	size_t count;

public:
	List() : head(nullptr), tail(nullptr), count(0) {}

	~List();
	List(const List&);
	List& operator=(const List&);
	List(List&&) noexcept;

	void push_back(const T&);
	bool pop_front(T&);          
	bool remove(const T&);     
	void clear();

	template <typename F>
	void for_each(F func) const;

	bool empty() const;
	size_t size() const;
};

template <typename T>
void List<T>::push_back(const T& value)
{
	Node* newNode = new Node(value);

	if (head == nullptr) 
	{
		head = newNode;
		tail = newNode;
		++count;
		return;
	}

	tail->next = newNode;
	tail = newNode;
	++count;
}

template <typename T>
bool List<T>::pop_front(T& value) {
	if (head == nullptr)
		return false;

	Node* temp = head;
	value = temp->data;
	head = head->next;

	if (head == nullptr)
		tail = nullptr;

	delete temp;
	--count;
	return true;
}

template <typename T>
bool List<T>::remove(const T& value)
{
	Node* prev = nullptr;
	Node* curr = head;

	while (curr != nullptr) 
	{
		if (curr->data == value)
		{
			if (prev == nullptr)
				head = curr->next;
			else
				prev->next = curr->next;

			if (curr == tail)
				tail = prev;

			delete curr;
			--count;
			return true;
		}

		prev = curr;
		curr = curr->next;
	}

	return false;
}

template <typename T>
void List<T>::clear()
{
	while (head != nullptr)
	{
		Node* temp = head;
		head = head->next;
		delete temp;
	}

	tail = nullptr;
	count = 0;
}

template <typename T>
List<T>::~List() 
{ 
	clear(); 
}

template <typename T>
List<T>::List(const List& other)
	: head(nullptr), tail(nullptr), count(0)
{
	for (Node* curr = other.head; curr != nullptr; curr = curr->next)
	{
		push_back(curr->data);
	}
}


template <typename T>
List<T>& List<T>::operator=(const List& other)
{
	if (this != &other)
	{
		clear();
		for (Node* curr = other.head; curr != nullptr; curr = curr->next)
		{
			push_back(curr->data);
		}
	}
	return *this;
}

template <typename T>
List<T>::List(List&& other) noexcept
	: head(other.head), tail(other.tail), count(other.count)
{
	other.head = nullptr;
	other.tail = nullptr;
	other.count = 0;
}

template <typename T>
bool List<T>::empty() const
{
	return this->count == 0;
}

template <typename T>
size_t List<T>::size() const {
	return this->count;
}

template <typename T>
template <typename F>
void List<T>::for_each(F func) const
{
	for (Node* curr = head; curr != nullptr; curr = curr->next)
	{
		func(curr->data);
	}
}