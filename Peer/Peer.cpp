#include <iostream>
#include "list.h"

int main()
{
	List<int> myList = List<int>();
	myList.push_back(55);
	myList.push_back(56);
	myList.push_back(57);

	myList.for_each([](const int& val) { std::cout << val << std::endl; });
}